/* Offline callback fixture. Compile against the exact patched RAOP source from
 * the production build. Clear test video enters at the normal renderer boundary. */
#define main receiver_main
#include "receiver.c"
#undef main
#include "raop.c"
#include <assert.h>

static raop_conn_t *test_connection(raop_t *r, bool owner)
{
    raop_conn_t *c = calloc(1, sizeof(*c));
    assert(c);
    c->raop = r;
    if (owner) {
        unsigned char unused[16] = {0};
        timing_protocol_t protocol = TP_NONE;
        c->raop_ntp = raop_ntp_init(r->logger, &r->callbacks, "127.0.0.1", 4, 0, &protocol);
        assert(c->raop_ntp);
        c->raop_rtp_mirror = raop_rtp_mirror_init(r->logger, &r->callbacks, c->raop_ntp, "127.0.0.1", 4, unused);
        assert(c->raop_rtp_mirror);
    }
    return c;
}

static void teardown(raop_conn_t *c, unsigned type)
{
    http_request_t *req = http_request_init();
    http_response_t *res = http_response_create();
    plist_t root = plist_new_dict(), streams = plist_new_array();
    if (type) {
        plist_t stream = plist_new_dict();
        plist_dict_set_item(stream, "type", plist_new_uint(type));
        plist_array_append_item(streams, stream);
    }
    plist_dict_set_item(root, "streams", streams);
    char *body = NULL;
    uint32_t size;
    plist_to_bin(root, &body, &size);
    char header[128];
    int n = snprintf(header, sizeof(header), "TEARDOWN /stream RTSP/1.0\r\nCSeq: 1\r\nContent-Length: %u\r\n\r\n", size);
    http_request_add_data(req, header, n);
    http_request_add_data(req, body, size);
    assert(http_request_is_complete(req));
    http_response_init(res, "RTSP/1.0", 200, "OK");
    raop_handler_teardown(c, req, res, NULL, NULL);
    http_response_destroy(res);
    http_request_destroy(req);
    plist_free(root);
    free(body);
}

int main(int argc, char **argv)
{
    assert(argc == 3);
    const char *dir = argv[1], *scenario = argv[2];
    assert(path(state_path, dir, "state") && path(temp_path, dir, "state.tmp"));
    assert(path(diag_path, dir, "diag") && path(diag_tmp, dir, "diag.tmp"));
    assert(path(end_path, dir, "receipt") && path(end_tmp, dir, "receipt.tmp"));
    ntp_global_init();
    raop_t r = {.logger=logger_init(), .callbacks={
        .media_event=observe_media, .video_reset=reset_video, .video_flush=end_video,
        .conn_reset=reset_connection, .enroll_pin_key=enroll}};
    httpd_callbacks_t hc = {0};
    r.httpd = httpd_init(r.logger, &hc, 0);
    logger_set_callback(r.logger, quiet_log, NULL);
    raop_conn_t *owner = test_connection(&r, true);
    assert(read_session_pin() >= 10000);
    signal(SIGUSR1, release_screen);
    signal(SIGPIPE, SIG_IGN);
    assert(!start_renderer());
    publish(WAITING);
    unsigned char bytes[65536];
    size_t len = fread(bytes, 1, sizeof(bytes), stdin);
    assert(len && len < sizeof(bytes));
    for (unsigned i=0; i<5; i++) {
        video_decode_struct frame = {.data=bytes,.data_len=(int)len,.ntp_time_remote=(uint64_t)i*40000000u};
        video(NULL, NULL, &frame);
        usleep(40000);
    }
    char ack;
    assert(read(feedback,&ack,1)==1 && ack=='P');
    publish(PLAYING);
    conn_destroy(test_connection(&r, false), CTRL_FIN);
    teardown(owner, 96);
    assert(phase == PLAYING && access(end_path, F_OK));
    if (!strcmp(scenario, "full")) teardown(owner, 0);
    else if (!strcmp(scenario, "video")) teardown(owner, 110);
    else if (!strncmp(scenario, "mirror_", 7)) {
        unsigned short port = 0;
        raop_rtp_mirror_start(owner->raop_rtp_mirror, &port, 0);
        int fd = socket(AF_INET, SOCK_STREAM, 0);
        struct sockaddr_in addr = {.sin_family=AF_INET, .sin_port=htons(port),.sin_addr.s_addr=htonl(INADDR_LOOPBACK)};
        assert(port && fd >= 0 && !connect(fd, (struct sockaddr *)&addr, sizeof(addr)));
        if (!strcmp(scenario, "mirror_reset")) {
            struct linger rst = {1,0};
            assert(!setsockopt(fd,SOL_SOCKET,SO_LINGER,&rst,sizeof(rst)));
        }
        if (!strcmp(scenario, "mirror_payload_fin")) {
            unsigned char header[128] = {0};
            header[0] = 8;
            header[4] = 2;
            assert(write(fd,header,sizeof(header)) == sizeof(header));
        }
        close(fd);
        for (int i=0;i<100;i++) {
            pthread_mutex_lock(&state_mu);
            bool seen = last_mirror_io == MIRROR_HEADER_FIN || last_mirror_io == MIRROR_PAYLOAD_FIN ||
                        phase == DRAINING;
            pthread_mutex_unlock(&state_mu);
            if (seen) break;
            usleep(10000);
        }
    }
    conn_destroy(owner, !strcmp(scenario,"timeout") ? CTRL_TIMEOUT :
                        !strcmp(scenario,"parse") ? CTRL_PARSE : CTRL_FIN);
    reset_video(NULL, RESET_TYPE_RTP_SHUTDOWN);
    assert(read(feedback,&ack,1)==1 && ack=='I');
    publish(WAITING);
    close(media);
    int status;
    assert(waitpid(renderer,&status,0)==renderer && WIFEXITED(status) && !WEXITSTATUS(status));
    close(feedback);
    httpd_destroy(r.httpd);
    logger_destroy(r.logger);
}
