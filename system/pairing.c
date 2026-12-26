// SPDX-License-Identifier: MIT
#define _GNU_SOURCE
#include "pairing.h"
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#define AGENT "/org/synapse/Settings/Pairing"
#define AGENT_IFACE "org.bluez.Agent1"
#define MAX_PACKET 1024
static volatile sig_atomic_t interrupted;
struct pairing {
    sd_bus *bus;
    const struct sc_pair_target *target;
    sd_bus_message *pending;
    int channel, tty;
    struct termios saved;
    bool termios_saved, started, done, success, abort, invalidated, released;
    const char *reason;
    uint64_t end, prompt_end;
    uint32_t sequence;
    unsigned prompt_count;
    const char *kind;
    char input[18]; size_t input_size;
};
static uint64_t now(void) {
    struct timespec t; if (clock_gettime(CLOCK_MONOTONIC, &t)) return UINT64_MAX;
    return (uint64_t)t.tv_sec * 1000000u + (uint64_t)t.tv_nsec / 1000u;
}
static void signal_stop(int signal_number) { (void)signal_number; interrupted = 1; }
static bool pin_valid(const char *p, size_t n, bool numeric) {
    if (!n || n > (numeric ? 6u : 16u)) return false;
    for (size_t i = 0; i < n; ++i) if (numeric ? (p[i] < '0' || p[i] > '9') : (p[i] < 32 || p[i] > 126)) return false;
    return true;
}
static void put32(unsigned char *p, uint32_t v) { for (int i = 3; i >= 0; --i) { p[i] = (unsigned char)v; v >>= 8; } }
static uint32_t get32(const unsigned char *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static void abort_pair(struct pairing *p, const char *reason) { p->abort = true; p->reason = reason; }
static bool packet(struct pairing *p, unsigned op, const char *text, size_t length) {
    unsigned char frame[MAX_PACKET] = {0};
    if (length > MAX_PACKET - 12) return false;
    memcpy(frame, "SBP1", 4); frame[4] = (unsigned char)op; put32(frame + 6, p->sequence);
    frame[10] = (unsigned char)(length >> 8); frame[11] = (unsigned char)length;
    memcpy(frame + 12, text, length);
    ssize_t n = send(p->channel, frame, length + 12, MSG_DONTWAIT | MSG_NOSIGNAL);
    explicit_bzero(frame, sizeof frame);
    return n == (ssize_t)length + 12;
}
static bool tty_write(struct pairing *p, const char *s, size_t n) {
    // Tiny bounded writes to the foreground controlling terminal only, never stdout/stderr.
    return write(p->tty, s, n) == (ssize_t)n;
}
static bool prompt(struct pairing *p, const char *kind, const char *secret, unsigned entered) {
    if (++p->prompt_count > 32 || entered > 6) { abort_pair(p, "prompt-limit"); return false; }
    ++p->sequence; p->kind = kind; p->input_size = 0;
    explicit_bzero(p->input, sizeof p->input);
    p->prompt_end = now() + 30000000u;
    if (p->prompt_end > p->end) p->prompt_end = p->end;
    if (p->channel >= 0) {
        char json[192];
        int n = snprintf(json, sizeof json, "{\"schema\":\"synapse.settings.bluetooth.prompt/v1\",\"kind\":\"%s\",\"entered\":%u}", kind, entered);
        if (n < 0 || (size_t)n >= sizeof json || !packet(p, 1, json, (size_t)n) ||
            (secret && !packet(p, 2, secret, strlen(secret)))) { abort_pair(p, "channel-closed"); return false; }
    } else {
        if (tcflush(p->tty, TCIFLUSH)) { abort_pair(p, "channel-closed"); return false; }
        const char *message = !strcmp(kind, "pin") ? "\nEnter device PIN (1-16 characters): " :
            !strcmp(kind, "passkey") ? "\nEnter passkey (0-999999): " :
            !strcmp(kind, "confirmation") ? "\nCompare code on device; type yes to accept: " :
            !strcmp(kind, "none") ? "\nPairing prompt closed.\n" : "\nType this code on the device: ";
        if (!tty_write(p, message, strlen(message)) ||
            (secret && (!tty_write(p, secret, strlen(secret)) || !tty_write(p, "\n", 1)))) { abort_pair(p, "channel-closed"); return false; }
    }
    return true;
}
static int reject(sd_bus_message *m, const char *name) {
    return sd_bus_reply_method_errorf(m, name, "Pairing request refused");
}
static void clear_pending(struct pairing *p) {
    if (p->pending) { (void)reject(p->pending, "org.bluez.Error.Canceled"); p->pending = sd_bus_message_unref(p->pending); }
}
static bool same_identity(const struct sc_pair_target *a, const struct sc_pair_target *b) {
    return !strcmp(a->id,b->id) && !strcmp(a->owner,b->owner) && !strcmp(a->path,b->path) &&
        !strcmp(a->adapter,b->adapter) && !strcmp(a->address,b->address) && !strcmp(a->address_type,b->address_type);
}
static int rpc(struct pairing *p, const char *path, const char *iface, const char *method, const char *types, const char *s, const char *s2) {
    sd_bus_message *m = NULL, *reply = NULL;
    int r = sd_bus_message_new_method_call(p->bus, &m, p->target->owner, path, iface, method);
    if (r >= 0) r = sd_bus_message_set_auto_start(m, 0);
    if (r >= 0) r = sd_bus_message_set_allow_interactive_authorization(m, 0);
    if (r >= 0 && !strcmp(types,"os")) r = sd_bus_message_append(m, "os", s, s2);
    else if (r >= 0 && !strcmp(types,"o")) r = sd_bus_message_append(m, "o", s);
    if (r >= 0) r = sd_bus_call(p->bus, m, 1000000u, NULL, &reply);
    sd_bus_message_unref(reply); sd_bus_message_unref(m); return r;
}
static int agent_method(sd_bus_message *m, void *data, sd_bus_error *error) {
    (void)error; struct pairing *p = data;
    const char *sender = sd_bus_message_get_sender(m), *method = sd_bus_message_get_member(m);
    (void)sd_bus_message_sensitive(m);
    if (!sender || strcmp(sender, p->target->owner)) return reject(m, "org.bluez.Error.Rejected");
    if (!strcmp(method, "Release")) {
        p->released = true; clear_pending(p); abort_pair(p, "agent-released");
        return sd_bus_reply_method_return(m, "");
    }
    if (!strcmp(method, "Cancel")) {
        if (p->pending) abort_pair(p, "cancelled");
        clear_pending(p); (void)prompt(p, "none", NULL, 0);
        // Display notifications may end normally; do not turn their Cancel into an approval.
        return sd_bus_reply_method_return(m, "");
    }
    const char *device = NULL;
    if (sd_bus_message_read(m, "o", &device) <= 0 || !device || strcmp(device, p->target->path) ||
        !p->started || p->abort || p->done || p->invalidated || !strcmp(method, "RequestAuthorization") || !strcmp(method, "AuthorizeService"))
        return reject(m, "org.bluez.Error.Rejected");
    if (p->pending) { abort_pair(p, "protocol-error"); return reject(m, "org.bluez.Error.Rejected"); }
    const char *kind = NULL, *secret = NULL;
    char digits[7] = {0}; uint32_t key = 0; uint16_t entered = 0;
    bool waiting = false;
    if (!strcmp(method, "RequestPinCode")) { kind = "pin"; waiting = true; }
    else if (!strcmp(method, "RequestPasskey")) { kind = "passkey"; waiting = true; }
    else if (!strcmp(method, "RequestConfirmation") || !strcmp(method, "DisplayPasskey")) {
        if (sd_bus_message_read(m, "u", &key) <= 0 || key > 999999) return reject(m, "org.bluez.Error.Rejected");
        if (!strcmp(method, "DisplayPasskey") && (sd_bus_message_read(m, "q", &entered) <= 0 || entered > 6)) return reject(m, "org.bluez.Error.Rejected");
        (void)snprintf(digits, sizeof digits, "%06u", key); secret = digits;
        waiting = !strcmp(method, "RequestConfirmation"); kind = waiting ? "confirmation" : "display-passkey";
        (void)sd_bus_message_sensitive(m);
    } else if (!strcmp(method, "DisplayPinCode")) {
        if (sd_bus_message_read(m, "s", &secret) <= 0 || !pin_valid(secret, strlen(secret), false)) return reject(m, "org.bluez.Error.Rejected");
        kind = "display-pin"; (void)sd_bus_message_sensitive(m);
    } else return reject(m, "org.bluez.Error.Rejected");
    bool sent = prompt(p, kind, secret, entered);
    explicit_bzero(digits, sizeof digits); explicit_bzero(&key, sizeof key);
    if (!sent) return reject(m, "org.bluez.Error.Canceled");
    if (waiting) { p->pending = sd_bus_message_ref(m); return 1; }
    return sd_bus_reply_method_return(m, "");
}
static const sd_bus_vtable agent_vtable[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_METHOD("Release", "", "", agent_method, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("Cancel", "", "", agent_method, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("RequestPinCode", "o", "s", agent_method, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("RequestPasskey", "o", "u", agent_method, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("RequestConfirmation", "ou", "", agent_method, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("DisplayPinCode", "os", "", agent_method, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("DisplayPasskey", "ouq", "", agent_method, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("RequestAuthorization", "o", "", agent_method, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("AuthorizeService", "os", "", agent_method, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_VTABLE_END
};
static int invalidation(sd_bus_message *m, void *data, sd_bus_error *error) {
    (void)error; struct pairing *p = data;
    if (sd_bus_message_is_signal(m, "org.freedesktop.DBus", "NameOwnerChanged")) {
        const char *name = NULL, *old = NULL, *next = NULL;
        if (sd_bus_message_read(m, "sss", &name, &old, &next) > 0 && !strcmp(name, "org.bluez") && strcmp(next, p->target->owner))
            p->invalidated = true;
    } else {
        const char *path = NULL;
        if (sd_bus_message_read(m, "o", &path) > 0 && (!strcmp(path,p->target->path) || !strcmp(path,p->target->adapter)))
            p->invalidated = true;
    }
    if (p->invalidated) abort_pair(p, "identity-lost");
    return 0;
}
static int paired_reply(sd_bus_message *m, void *data, sd_bus_error *error) {
    (void)error; struct pairing *p = data;
    p->done = true;
    const char *sender = sd_bus_message_get_sender(m);
    p->success = !sd_bus_message_is_method_error(m, NULL) && sender && !strcmp(sender,p->target->owner) && sd_bus_message_has_signature(m, "");
    return 1;
}
static bool channel_valid(int fd) {
    struct ucred peer; socklen_t n = sizeof peer; int type = 0; socklen_t t = sizeof type;
    struct sockaddr_un address; socklen_t a = sizeof address;
    return getsockopt(fd,SOL_SOCKET,SO_TYPE,&type,&t)==0 && type==SOCK_SEQPACKET &&
        getsockopt(fd,SOL_SOCKET,SO_PEERCRED,&peer,&n)==0 && peer.uid==getuid() && peer.pid==getppid() &&
        getpeername(fd,(struct sockaddr *)&address,&a)==0 && address.sun_family==AF_UNIX && a==sizeof(sa_family_t);
}
static void response(struct pairing *p, unsigned op, uint32_t sequence, const char *text, size_t size) {
    if (op==18 && !sequence && !size) { abort_pair(p,"cancelled"); return; }
    if (!p->pending || sequence!=p->sequence || (op!=16 && op!=17) || (op==17 && size)) { abort_pair(p,"protocol-error"); return; }
    if (op==17) { clear_pending(p); abort_pair(p,"rejected"); return; }
    bool numeric=!strcmp(p->kind,"passkey"), confirmation=!strcmp(p->kind,"confirmation");
    if (confirmation ? size!=0 : !pin_valid(text,size,numeric)) { abort_pair(p,"invalid-response"); return; }
    struct sc_pair_target fresh;
    if (sc_pair_snapshot(p->target->id,&fresh) || !same_identity(p->target,&fresh) || !fresh.eligible || p->invalidated || p->abort || !p->pending || sequence != p->sequence) { abort_pair(p,"identity-lost"); return; }
    sd_bus_message *reply=NULL;
    int r=sd_bus_message_new_method_return(p->pending,&reply);
    if (r>=0) r=sd_bus_message_sensitive(reply);
    char pin[17]={0}; uint32_t key=0;
    if (r>=0 && !confirmation) {
        memcpy(pin,text,size);
        if (numeric) { for (size_t i=0;i<size;++i) key=key*10u+(unsigned)(pin[i]-'0'); r=sd_bus_message_append(reply,"u",key); }
        else r=sd_bus_message_append(reply,"s",pin);
    }
    if (r>=0) r=sd_bus_send(p->bus,reply,NULL);
    explicit_bzero(pin,sizeof pin); explicit_bzero(&key,sizeof key); sd_bus_message_unref(reply);
    p->pending=sd_bus_message_unref(p->pending);
    if (r<0) abort_pair(p,"request-failed");
    (void)prompt(p,"none",NULL,0);
}
static void receive(struct pairing *p) {
    unsigned char buffer[MAX_PACKET+1]={0};
    ssize_t n=recv(p->channel,buffer,sizeof buffer,MSG_DONTWAIT|MSG_TRUNC);
    if (n<0 && (errno==EAGAIN || errno==EINTR)) return;
    if (n<12 || n>MAX_PACKET || memcmp(buffer,"SBP1",4) || buffer[5] || (unsigned)n!=12u+((unsigned)buffer[10]<<8)+buffer[11]) abort_pair(p,"protocol-error");
    else response(p,buffer[4],get32(buffer+6),(const char *)buffer+12,(size_t)n-12);
    explicit_bzero(buffer,sizeof buffer);
}
static void terminal_input(struct pairing *p) {
    char c=0; ssize_t n=read(p->tty,&c,1);
    if (n<0 && (errno==EAGAIN || errno==EINTR)) return;
    if (n!=1) { abort_pair(p,"channel-closed"); return; }
    if (c=='\n' || c=='\r') {
        if (!strcmp(p->kind,"confirmation")) response(p,p->input_size==3 && !memcmp(p->input,"yes",3)?16:17,p->sequence,"",0);
        else if (p->pending) response(p,16,p->sequence,p->input,p->input_size);
        explicit_bzero(p->input,sizeof p->input); p->input_size=0;
    } else if (p->input_size>=sizeof p->input-1 || !p->pending) abort_pair(p,"invalid-response");
    else p->input[p->input_size++]=c;
}
int sc_pair_run(sd_bus *bus, const struct sc_pair_target *target, int channel, struct sc_pair_result *result) {
    struct pairing p={.bus=bus,.target=target,.channel=channel,.tty=-1,.reason="request-failed",.kind="none"};
    result->status="unavailable"; result->reason="channel-unavailable";
    if (channel>=0 && !channel_valid(channel)) return 3;
    struct rlimit zero={0,0};
    if (setrlimit(RLIMIT_CORE,&zero) || prctl(PR_SET_DUMPABLE,0) || sd_bus_set_method_call_timeout(bus,1000000u)<0) {
        result->reason="protection-unavailable"; return 3;
    }
    if (channel<0) {
        p.tty=open("/dev/tty",O_RDWR|O_CLOEXEC|O_NOFOLLOW|O_NONBLOCK);
        if (p.tty<0 || !isatty(p.tty) || tcgetpgrp(p.tty)!=getpgrp() || tcgetattr(p.tty,&p.saved)) { if(p.tty>=0)close(p.tty); return 3; }
        p.termios_saved=true;
    }
    struct sigaction action={0}, old_int, old_term, old_alarm; action.sa_handler=signal_stop; sigemptyset(&action.sa_mask);
    interrupted=0;
    bool have_int=sigaction(SIGINT,&action,&old_int)==0;
    bool have_term=have_int && sigaction(SIGTERM,&action,&old_term)==0;
    bool have_alarm=have_term && sigaction(SIGALRM,&action,&old_alarm)==0;
    struct termios mode=p.saved; mode.c_lflag&=(tcflag_t)~ECHO;
    if (!have_alarm || (p.termios_saved && tcsetattr(p.tty,TCSAFLUSH,&mode))) {
        if(have_alarm)(void)sigaction(SIGALRM,&old_alarm,NULL);
        if(have_term)(void)sigaction(SIGTERM,&old_term,NULL);
        if(have_int)(void)sigaction(SIGINT,&old_int,NULL);
        if(p.tty>=0)close(p.tty);
        result->reason="protection-unavailable";return 3;
    }
    uint64_t duration=120000000u;
#ifdef SYNAPSE_SYSTEM_TEST_HOOKS
    const char *ms=getenv("SYNAPSE_SYSTEM_TEST_PAIR_MS");
    if (ms && strlen(ms)<=6) { char *end=NULL; unsigned long v=strtoul(ms,&end,10); if(end && !*end && v>=50 && v<=120000)duration=v*1000u; }
#endif
    p.end=now()+duration; p.prompt_end=p.end;
    sd_bus_slot *agent=NULL,*pair=NULL,*owner_watch=NULL,*object_watch=NULL;
    bool registered=false; int code=3;
    char match[512];
    if (sd_bus_add_match(bus,&owner_watch,"type='signal',sender='org.freedesktop.DBus',interface='org.freedesktop.DBus',member='NameOwnerChanged',arg0='org.bluez'",invalidation,&p)<0) goto done;
    (void)snprintf(match,sizeof match,"type='signal',sender='%s',interface='org.freedesktop.DBus.ObjectManager',member='InterfacesRemoved'",target->owner);
    if (sd_bus_add_match(bus,&object_watch,match,invalidation,&p)<0 || sd_bus_add_object_vtable(bus,&agent,AGENT,AGENT_IFACE,agent_vtable,&p)<0) goto done;
    if(channel>=0)receive(&p);
    if(p.abort || interrupted) { result->reason=p.abort?p.reason:"cancelled"; goto done; }
    if (rpc(&p,"/org/bluez","org.bluez.AgentManager1","RegisterAgent","os",AGENT,"KeyboardDisplay")<0) { result->reason="agent-unavailable"; goto done; }
    registered=true;
    struct sc_pair_target fresh;
    if (sc_pair_snapshot(target->id,&fresh) || strcmp(fresh.confirmation,target->confirmation) || p.invalidated || p.abort) {
        result->status="conflict"; result->reason="state-conflict"; code=4; goto done;
    }
    if(channel>=0)receive(&p);
    if(p.abort || interrupted) { result->reason=p.abort?p.reason:"cancelled"; goto done; }
    sd_bus_message *m=NULL;
    int r=sd_bus_message_new_method_call(bus,&m,target->owner,target->path,"org.bluez.Device1","Pair");
    if(r>=0)r=sd_bus_message_set_auto_start(m,0);
    if(r>=0)r=sd_bus_message_set_allow_interactive_authorization(m,0);
    if(r>=0)r=sd_bus_call_async(bus,&pair,m,paired_reply,&p,duration);
    sd_bus_message_unref(m);
    if(r<0) { result->reason="request-failed"; goto done; }
    result->attempted=true; p.started=true;
    while (!p.done && !p.abort) {
        int processed=sd_bus_process(bus,NULL);
        if(processed<0){abort_pair(&p,"request-failed");break;}
        if(interrupted){abort_pair(&p,"cancelled");break;}
        if(now()>=p.end || (strcmp(p.kind,"none") && now()>=p.prompt_end)){abort_pair(&p,"timeout");break;}
        if(processed>0)continue;
        struct pollfd fds[2]={{sd_bus_get_fd(bus),POLLIN,0},{channel>=0?channel:p.tty,POLLIN,0}};
        if(poll(fds,2,50)<0 && errno!=EINTR){abort_pair(&p,"channel-closed");break;}
        if(fds[1].revents&(POLLIN|POLLHUP|POLLERR)){if(channel>=0)receive(&p);else terminal_input(&p);}
    }
    if (p.done && p.success && p.pending) abort_pair(&p, "protocol-error");
    clear_pending(&p);
    // Device1.CancelPairing is not caller-scoped in BlueZ 5.87. Never call it:
    // connection closure triggers the requestor's own bonding disconnect watch.
    // A failed/cancelled attempt remains uncertain; never retry or RemoveDevice.
    result->paired_observed=!p.invalidated && !sc_pair_snapshot(target->id,&fresh) && same_identity(target,&fresh) && fresh.paired;
    for (unsigned i=0; i<128; ++i) {
        int processed=sd_bus_process(bus,NULL);
        if(processed<=0) { if(processed<0)abort_pair(&p,"request-failed"); break; }
        if(i==127)abort_pair(&p,"prompt-limit");
    }
    if(p.invalidated)result->paired_observed=false;
    if(p.done && p.success && !p.abort && result->paired_observed) {result->status="paired";result->reason="none";code=0;}
    else {result->status="uncertain";result->reason=p.abort?p.reason:"readback-failed";code=1;}
done:
    clear_pending(&p);
    (void)prompt(&p,"none",NULL,0);
    if(registered && !p.released) (void)rpc(&p,"/org/bluez","org.bluez.AgentManager1","UnregisterAgent","o",AGENT,NULL);
    sd_bus_slot_unref(pair);sd_bus_slot_unref(agent);sd_bus_slot_unref(object_watch);sd_bus_slot_unref(owner_watch);
    sd_bus_close(bus); // discharge this caller before any potentially blocked stdout write
    if(p.termios_saved)(void)tcsetattr(p.tty,TCSAFLUSH,&p.saved);
    (void)sigaction(SIGINT,&old_int,NULL);(void)sigaction(SIGTERM,&old_term,NULL);(void)sigaction(SIGALRM,&old_alarm,NULL);
    if(p.tty>=0)close(p.tty);
    explicit_bzero(p.input,sizeof p.input);
    return code;
}
