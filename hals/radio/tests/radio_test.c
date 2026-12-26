#include "ril_handlers.h"
#include "ril_multiclient.h"
#include "ril_nv.h"
#include "ril_request.h"
#include "ril_rfs.h"
#include "ril_text.h"
#include "xmm6262_hsic.h"

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <semaphore.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static struct ril_transport_callbacks cb;
static uint8_t reply[4110], indication[1024];
static size_t reply_length, ind_length;
static int ind_id, sent_mode, activation;
static sem_t completed, sent;
static struct ril_cb_entry snapshot;
static int error[8];

void ril_transport_set_callbacks(const struct ril_transport_callbacks *c) { cb = *c; }
int ril_multiclient_complete(RIL_Token t, int e, const void *p, size_t n) { return 0; }

int ril_transport_send_rfs(const void *data, size_t n) {
    assert(n <= sizeof(reply) && !reply_length);
    memcpy(reply, data, n);
    reply_length = n;
    return 0;
}

static void packet(int group, int index, int type, const uint8_t *data, size_t len) {
    struct sipc4_packet p = {.group=group, .index=index, .type=type, .length=len+7,
                             .payload=data, .payload_size=len};
    cb.ipc(&p, cb.context);
}

int ril_transport_send(uint8_t g, uint8_t i, uint8_t t, const void *data, size_t n, uint8_t *seq) {
    const uint8_t *p = data;
    *seq = 3;
    if (g == 4 && i == 14) {
        if (t == 3) { assert(n >= 3); activation = p[0]; }
        const uint8_t config[] = {1, 2, 8, 1, 50, 0};
        packet(g, i, 2, config, sizeof(config));
    } else if (g == 12 && i == 8) {
        sent_mode = p[0];
        packet(g, i, 2, NULL, 0);
    } else sem_post(&sent);
    return 0;
}

static void done(RIL_Token t, int e, void *data, size_t n) {
    int idx = (int)(uintptr_t)t;
    assert(idx > 0 && idx < 8);
    error[idx] = e;
    if (idx == 2 && !e) {
        assert(n == sizeof(snapshot));
        memcpy(&snapshot, data, n);
    }
    sem_post(&completed);
}

static void unsol(int id, const void *data, size_t n) {
    ind_id = id;
    ind_length = n;
    assert(n <= sizeof(indication));
    if (n) memcpy(indication, data, n);
}

static uint32_t u32(const uint8_t *p) {
    return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24);
}
static void put(uint8_t *p, uint32_t v) {
    for (int i=0; i<4; ++i) p[i] = v >> (8*i);
}

static void receive_frame(const uint8_t *data, size_t n, void *ctx) {
    assert(!sipc4_rfs_stream_feed(ctx, data, n, cb.rfs, cb.context));
}

static int rfs(int cmd, const uint8_t *p, size_t n) {
    uint8_t *wire = calloc(1, n+8);
    assert(wire);
    wire[0] = 0x7f;
    wire[n+7] = 0x7e;
    uint8_t *frame = wire+1;
    put(frame, n+6);
    frame[4] = cmd;
    frame[5] = 73;
    if (n) memcpy(frame+6, p, n);
    reply_length = 0;
    struct xmm6262_hdlc_parser hdlc;
    struct sipc4_rfs_stream stream;
    xmm6262_hdlc_init(&hdlc, 1);
    sipc4_rfs_stream_init(&stream);
    xmm6262_hdlc_feed(&hdlc, wire, 3, receive_frame, &stream);
    for (size_t i=3; i<n+8; i+=257) {
        size_t chunk = n+8-i < 257 ? n+8-i : 257;
        xmm6262_hdlc_feed(&hdlc, wire+i, chunk, receive_frame, &stream);
    }
    assert(stream.accepted == 1);
    sipc4_rfs_stream_destroy(&stream);
    xmm6262_hdlc_destroy(&hdlc);
    free(wire);
    assert(reply_length >= 14 && u32(reply) == reply_length && reply[5] == 73);
    assert(reply[4] == (cmd == 21 ? 2 : cmd));
    return (int32_t)u32(reply+6);
}

static void test_files(void) {
    uint8_t p[1100] = {0};
    put(p, O_CREAT | O_RDWR); put(p+4, 8); memcpy(p+8, "/efs/abc", 8);
    int handle = rfs(17, p, 16);
    assert(handle > 0);
    put(p, handle); put(p+4, 3); memcpy(p+8, "xyz", 3);
    assert(rfs(4, p, 11) == 3);
    assert(rfs(19, p, 4) == 0 && u32(reply+12) == 3);
    put(p+4, 0); put(p+8, SEEK_SET);
    assert(rfs(5, p, 12) == 0 && u32(reply+10) == 0);
    put(p+4, 3);
    assert(rfs(3, p, 8) == 3 && !memcmp(reply+14, "xyz", 3));
    assert(rfs(4, p, 9) == -1);
    put(p+4, 1);
    assert(rfs(18, p, 8) == 0);
    assert(rfs(6, p, 4) == 0 && rfs(6, p, 4) == -1);
    put(p, 3); memcpy(p+4, "abc", 3);
    assert(rfs(10, p, 7) == 0 && u32(reply+12) == 1);
    put(p+1028, 3); memcpy(p+1032, "def", 3);
    assert(rfs(9, p, 1035) == 0);
    memcpy(p+4, "def", 3);
    assert(rfs(8, p, 1032) == 1 && reply[14] == 'x');
    assert(rfs(11, p, 7) == 0);
    assert(rfs(12, p, 7) == 0);
    put(p, 4); memcpy(p+4, "/efs", 4);
    handle = rfs(14, p, 8);
    assert(handle > 0);
    put(p, handle);
    assert(rfs(15, p, 4) == 0 && !memcmp(reply+14, "def", 3));
    assert(rfs(16, p, 4) == 0);
    put(p, 3); memcpy(p+4, "def", 3);
    assert(rfs(13, p, 7) == 0);
    handle = rfs(20, p, 7);
    assert(handle > 0);
    put(p, handle);
    assert(!rfs(6, p, 4));
    put(p, O_WRONLY); put(p+4, 3); memcpy(p+8, "def", 3);
    put(p+1032, 2); memcpy(p+1036, "OK", 2);
    assert(!rfs(7, p, 1038) && u32(reply+10) == 2);
    put(p, 6); memcpy(p+4, "../bad", 6);
    assert(rfs(20, p, 10) == -1);
    assert(!symlink("..", RIL_DATA_DIR "/rfs/link"));
    put(p, 8); memcpy(p+4, "link/bad", 8);
    assert(rfs(20, p, 12) == -1);
    assert(access(RIL_DATA_DIR "/bad", F_OK) < 0);
    for (int i=3; i<=20; ++i) {
        rfs(i, NULL, 0);
        assert(u32(reply + (i == 5 || i == 7 ? 10 : 6)) == UINT32_MAX);
    }
}

static void test_nv(void) {
    uint8_t *boot = NULL;
    assert(!ril_nv_load(RIL_NV_PATH, &boot, RIL_NV_SIZE) && boot && boot[5]==5);
    free(boot);
    uint8_t p[10] = {5,0,0,0,2,0,0,0,0xad,0xde};
    rfs(1, p, 8);
    assert(reply_length == 527 && reply[6] && u32(reply+7)==5 && u32(reply+11)==2);
    assert(reply[15]==5 && reply[16]==6);
    rfs(2, p, 10);
    assert(reply_length == 15 && reply[6]);
    ril_rfs_reset();
    rfs(1, p, 8);
    assert(reply[6] && !memcmp(reply+15,p+8,2));
    int fd = open(RIL_NV_PATH, O_RDONLY);
    uint8_t b;
    assert(fd>=0 && pread(fd,&b,1,5)==1 && b==5);
    close(fd);
    put(p,RIL_NV_SIZE-1);
    rfs(2,p,10); assert(!reply[6]);
    put(p,0);
    rfs(2,p,9); assert(!reply[6]);
    uint8_t *all = calloc(1, RIL_NV_SIZE+8);
    assert(all);
    put(all+4,RIL_NV_SIZE);
    all[8] = 0xcd;
    rfs(21,all,RIL_NV_SIZE+8);
    free(all);
    assert(reply[6] && u32(reply+11)==RIL_NV_SIZE);
    ril_rfs_reset();
    rfs(1,p,8); assert(reply[15]==0xcd);
    ril_rfs_reset();
    fd = open(RIL_DATA_DIR "/nv.bin", O_WRONLY);
    assert(fd>=0 && pwrite(fd,"X",1,64)==1);
    close(fd);
    rfs(1,p,8); assert(reply[6] && reply[15]==0 && reply[16]==1);
    ril_rfs_reset();
    assert(!truncate(RIL_NV_PATH ".md5", 8));
    rfs(1,p,8); assert(reply[6]);
    ril_rfs_reset();
    assert(!truncate(RIL_NV_BACKUP, 8));
    rfs(1,p,8); assert(!reply[6]);
    boot = NULL;
    assert(ril_nv_load(RIL_NV_PATH, &boot, RIL_NV_SIZE) < 0 && !boot);
}

static void request(int id, const void *data, size_t n, uintptr_t token) {
    ril_request_submit(id, data, n, (void *)token);
    assert(!sem_wait(&completed));
    assert(error[token] == 0);
}

static void test_indications(void) {
    uint8_t ussd[] = {2,15,2,0xcf,0x25};
    packet(12,8,3,ussd,sizeof(ussd));
    assert(ind_id==1006 && ind_length==3 && !memcmp(indication,"\1OK",3));
    request(29,"1",2,1); assert(sent_mode==2);
    request(29,"1",2,1); assert(sent_mode==1);
    uint8_t unicode[] = {1,0x48,2,0x4f,0x60};
    packet(12,8,3,unicode,sizeof(unicode));
    assert(ind_id==1006 && ind_length==4 && !memcmp(indication,"\0\xe4\xbd\xa0",4));
    uint8_t latin[] = {1,0x44,2,'A',0xe9};
    packet(12,8,3,latin,sizeof(latin));
    assert(ind_length==4 && !memcmp(indication,"\0A\xc3\xa9",4));
    uint8_t end[] = {3};
    packet(12,8,3,end,sizeof(end));
    assert(ind_id==1006 && ind_length==1 && indication[0]==2);
    ind_id = 0;
    packet(12,8,3,unicode,sizeof(unicode)-1); assert(!ind_id);
    uint8_t stk[] = {0,5,0x85,3,'S','I','M'};
    packet(14,10,3,stk,sizeof(stk));
    assert(ind_id==11003 && ind_length==3 && !memcmp(indication,"SIM",3));
    ind_id=0;
    packet(14,10,3,stk,4); assert(!ind_id);
    uint8_t sim[] = {0x85,3,0x80,0x4f,0x60};
    packet(14,10,3,sim,sizeof(sim));
    assert(ind_id==11003 && ind_length==3 && !memcmp(indication,"\xe4\xbd\xa0",3));
    uint8_t broadcast[90] = {0,88,0,1,0,50,0,0x11};
    packet(4,13,3,broadcast,90);
    assert(ind_id==1021 && ind_length==88 && !memcmp(indication,broadcast+2,88));
    request(89,NULL,0,2); assert(snapshot.from==50 && snapshot.to==50);
    struct ril_cb_entry entry = {45,55,1,15,1};
    const struct ril_cb_entry *ptr = &entry;
    request(90,&ptr,sizeof(ptr),1);
    request(89,NULL,0,2);
    assert(snapshot.from==45 && snapshot.to==55 && snapshot.dcs_from==1 && snapshot.dcs_to==15);
    int active=1;
    request(91,&active,sizeof(active),1); assert(activation==1);
    ind_id=0;
    packet(4,13,3,broadcast,90); assert(!ind_id);
    broadcast[6]=7;
    packet(4,13,3,broadcast,90); assert(ind_id==1021);
    active=0;
    request(91,&active,sizeof(active),1); assert(activation==2);
    ind_id=0;
    packet(4,13,3,broadcast,90); assert(!ind_id);
    ril_request_submit(9,NULL,0,(void *)3);
    assert(!sem_wait(&sent));
    ril_request_submit(9,NULL,0,(void *)4);
    const uint8_t reset=2;
    packet(1,3,3,&reset,1);
    assert(!sem_wait(&completed) && !sem_wait(&completed));
    assert(error[3]==1 && error[4]==1 && ind_id==1047);
    assert(ril_request_internal_radio_state()==RECON_RIL_RADIO_UNAVAILABLE);
}

static void test_sound(void) {
    static struct ril_command cmd;
    uint8_t raw[30] = {8, 5, 0, 6, 6, 0};
    assert(!ril_handler_prepare(59, raw, 6, &cmd));
    assert(cmd.group == 9 && cmd.index == 3 && cmd.type == 3 && cmd.payload_length == 2 && cmd.payload[0] == 6);
    const struct { uint8_t sub, index, size; } more[] = {{7, 7, 1}, {8, 5, 2}, {9, 6, 1}, {14, 12, 26}};
    for (size_t i = 0; i < sizeof(more) / sizeof(more[0]); ++i) {
        raw[1] = more[i].sub;
        raw[3] = 4 + more[i].size;
        assert(!ril_handler_prepare(59, raw, raw[3], &cmd));
        assert(cmd.group == 9 && cmd.index == more[i].index && cmd.type == 3 && cmd.payload_length == more[i].size);
        --raw[3];
        assert(ril_handler_prepare(59, raw, raw[3], &cmd) < 0);
    }
}

static void test_sim_access(void) {
    static struct ril_command cmd;
    struct ril_sim_apdu apdu = {7, {0x01, 0xa4, 0x04, 0x00, 0x01, 0xa0, 0x00}};
    assert(!ril_handler_prepare(114, &apdu, sizeof(apdu), &cmd));
    assert(cmd.group == 5 && cmd.index == 6 && cmd.type == 2 && cmd.payload_length == 263);
    assert(cmd.payload[0] == 0 && cmd.payload[1] == 7 && !memcmp(cmd.payload + 2, apdu.data, 7));
    assert(cmd.expected_group == 5 && cmd.expected_index == 6 && cmd.expected_type == 2);
    apdu.length = RIL_SIM_APDU_MAX + 1;
    assert(ril_handler_prepare(114, &apdu, sizeof(apdu), &cmd) == -3);

    _Alignas(8) uint8_t out[1024];
    size_t n = 0;
    const struct ril_sim_apdu_response *r = (const void *)out;
    const uint8_t opened[] = {0, 3, 1, 0x90, 0, 0xee};
    assert(!ril_handler_decode_response(RIL_RESPONSE_SIM_APDU, opened, sizeof(opened), out, sizeof(out), &n));
    assert(n == sizeof(*r) && r->sw1 == 0x90 && !r->sw2 && r->length == 1 && r->data[0] == 1);
    const uint8_t truncated[] = {1, 0, 1, 0x90, 0};
    assert(ril_handler_decode_response(RIL_RESPONSE_SIM_APDU, truncated, sizeof(truncated), out, sizeof(out), &n) < 0);
    const uint8_t envelope[] = {0x62, 0, 2, 0xaa, 0xbb};
    assert(!ril_handler_decode_response(RIL_RESPONSE_ENVELOPE_STATUS, envelope, sizeof(envelope), out, sizeof(out), &n));
    assert(r->sw1 == 0x62 && r->length == 2 && r->data[1] == 0xbb);
    assert(!ril_handler_prepare(107, "d100", 5, &cmd) && cmd.response_kind == RIL_RESPONSE_ENVELOPE_STATUS);

    const uint8_t scan[] = {3, 3,'5','0','2','1','5','3',3,0,0, 2,'5','0','2','1','2','#',4,0,0,
                            3,'5','0','2','1','5','3',3,0,0};
    const struct ril_scan_entry *e = (const void *)out;
    assert(!ril_handler_prepare(142, NULL, 0, &cmd) && cmd.group == 8 && cmd.index == 4);
    assert(!ril_handler_decode_response(cmd.response_kind, scan, sizeof(scan), out, sizeof(out), &n));
    assert(n == 2 * sizeof(*e) && e[0].status == 2 && e[0].technology == 2 && !strcmp(e[0].numeric, "502153"));
    assert(e[1].status == 1 && e[1].technology == 3 && !strcmp(e[1].numeric, "50212"));
}

int main(void) {
    struct sipc4_flow flow = {0};
    uint8_t cmd[] = {0xca,0,0x88,0,0xcb,0};
    sipc4_flow_feed(&flow,cmd,1); assert(!flow.suspended);
    sipc4_flow_feed(&flow,cmd+1,3); assert(flow.suspended);
    sipc4_flow_feed(&flow,cmd+4,2); assert(!flow.suspended);
    const RIL_Env env = {.OnRequestComplete=done,.OnUnsolicitedResponse=unsol};
    assert(!sem_init(&completed,0,0) && !sem_init(&sent,0,0));
    assert(!ril_request_engine_init(&env));
    ril_request_set_radio_state(RECON_RIL_RADIO_SIM_READY);
    test_files();
    test_nv();
    test_indications();
    test_sim_access();
    test_sound();
    puts("PASS: XMM6262 SIM access, scan, RFS, NV, flow control, USSD, STK, CB and reset");
}
