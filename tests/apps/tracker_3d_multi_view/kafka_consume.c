/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/* librdkafka consumer. Writes each mv3dt payload unchanged. */
#include <librdkafka/rdkafka.h>

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int write_payload(const char *dir, int index, const void *data, size_t n)
{
    char path[512];
    FILE *fp;
    int wrote;
    wrote = snprintf(path, sizeof path, "%s/msg-%06d.bin", dir, index);
    if (wrote < 0 || (size_t)wrote >= sizeof path)
        return -1;
    fp = fopen(path, "wb");
    if (!fp)
        return -1;
    if (n && fwrite(data, 1, n, fp) != n) {
        fclose(fp);
        return -1;
    }
    if (fclose(fp) != 0)
        return -1;
    return 0;
}

int main(int argc, char **argv)
{
    const char *broker;
    const char *topic;
    const char *dir;
    int idle_ms;
    char errstr[256];
    rd_kafka_conf_t *conf;
    rd_kafka_t *rk;
    rd_kafka_topic_partition_list_t *topics;
    rd_kafka_resp_err_t err;
    int count = 0;
    int idle = 0;
    const char *done;
    if (argc != 6) {
        fprintf(stderr, "usage: %s broker topic dir idle_ms done_file\n", argv[0]);
        return 2;
    }
    broker = argv[1];
    topic = argv[2];
    dir = argv[3];
    idle_ms = atoi(argv[4]);
    done = argv[5];
    if (idle_ms < 200)
        idle_ms = 200;
    conf = rd_kafka_conf_new();
    if (rd_kafka_conf_set(conf, "bootstrap.servers", broker, errstr, sizeof errstr) !=
            RD_KAFKA_CONF_OK ||
        rd_kafka_conf_set(conf, "group.id", "tracker_3d_multi_view-mv3dt", errstr, sizeof errstr) !=
            RD_KAFKA_CONF_OK ||
        rd_kafka_conf_set(conf, "auto.offset.reset", "earliest", errstr, sizeof errstr) !=
            RD_KAFKA_CONF_OK ||
        rd_kafka_conf_set(conf, "enable.auto.commit", "true", errstr, sizeof errstr) !=
            RD_KAFKA_CONF_OK) {
        fprintf(stderr, "kafka conf: %s\n", errstr);
        return 1;
    }
    rk = rd_kafka_new(RD_KAFKA_CONSUMER, conf, errstr, sizeof errstr);
    if (!rk) {
        fprintf(stderr, "kafka new: %s\n", errstr);
        return 1;
    }
    rd_kafka_poll_set_consumer(rk);
    topics = rd_kafka_topic_partition_list_new(1);
    {
        rd_kafka_topic_partition_t *part = rd_kafka_topic_partition_list_add(topics, topic, 0);
        part->offset = RD_KAFKA_OFFSET_BEGINNING;
    }
    err = rd_kafka_assign(rk, topics);
    rd_kafka_topic_partition_list_destroy(topics);
    if (err) {
        fprintf(stderr, "kafka assign: %s\n", rd_kafka_err2str(err));
        rd_kafka_destroy(rk);
        return 1;
    }
    for (;;) {
        rd_kafka_message_t *msg = rd_kafka_consumer_poll(rk, 200);
        if (!msg) {
            if (access(done, F_OK) == 0) {
                idle += 200;
                if (idle >= idle_ms)
                    break;
            }
            continue;
        }
        idle = 0;
        if (msg->err) {
            if (msg->err != RD_KAFKA_RESP_ERR__PARTITION_EOF &&
                msg->err != RD_KAFKA_RESP_ERR__TIMED_OUT)
                fprintf(stderr, "kafka: %s\n", rd_kafka_message_errstr(msg));
            rd_kafka_message_destroy(msg);
            continue;
        }
        if (write_payload(dir, count, msg->payload, msg->len) != 0) {
            fprintf(stderr, "write payload %d failed\n", count);
            rd_kafka_message_destroy(msg);
            rd_kafka_consumer_close(rk);
            rd_kafka_destroy(rk);
            return 1;
        }
        count++;
        rd_kafka_message_destroy(msg);
    }
    printf("consumed %d\n", count);
    rd_kafka_consumer_close(rk);
    rd_kafka_destroy(rk);
    return 0;
}
