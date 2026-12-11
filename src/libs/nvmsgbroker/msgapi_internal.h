#ifndef MSGAPI_INTERNAL_H
#define MSGAPI_INTERNAL_H
#include <stddef.h>
#include "nvds_msgapi.h"

#define MSGAPI_KIND_MEM 1
#define MSGAPI_KIND_KAFKA 2
#define MSGAPI_KIND_REDIS 3
#define MSGAPI_KIND_AMQP 4
#define MSGAPI_KIND_MQTT 5
#define MSGAPI_KIND_AZURE 6

#ifdef MAINSTREAM_HAVE_RDKAFKA
NvDsMsgApiHandle msgapi_kafka_connect(char *connection_str, nvds_msgapi_connect_cb_t connect_cb,
                                      char *config_path);
NvDsMsgApiErrorType msgapi_kafka_send(NvDsMsgApiHandle h, char *topic, const uint8_t *payload,
                                      size_t nbuf);
NvDsMsgApiErrorType msgapi_kafka_send_async(NvDsMsgApiHandle h, char *topic, const uint8_t *payload,
                                            size_t nbuf, nvds_msgapi_send_cb_t cb, void *user);
NvDsMsgApiErrorType msgapi_kafka_subscribe(NvDsMsgApiHandle h, char **topics, int num_topics,
                                           nvds_msgapi_subscribe_request_cb_t cb, void *user);
void msgapi_kafka_do_work(NvDsMsgApiHandle h);
NvDsMsgApiErrorType msgapi_kafka_disconnect(NvDsMsgApiHandle h);
#endif
/* Redis: DS share-connection signature; GLib only, always built. */
NvDsMsgApiErrorType msgapi_redis_connection_signature(char *broker_str, char *cfg, char *output_str,
                                                      int max_len);
#ifdef MAINSTREAM_HAVE_HIREDIS
NvDsMsgApiHandle msgapi_redis_connect(char *connection_str, nvds_msgapi_connect_cb_t connect_cb,
                                      char *config_path);
NvDsMsgApiErrorType msgapi_redis_send(NvDsMsgApiHandle h, char *topic, const uint8_t *payload,
                                      size_t nbuf);
NvDsMsgApiErrorType msgapi_redis_send_async(NvDsMsgApiHandle h, char *topic, const uint8_t *payload,
                                            size_t nbuf, nvds_msgapi_send_cb_t cb, void *user);
NvDsMsgApiErrorType msgapi_redis_subscribe(NvDsMsgApiHandle h, char **topics, int num_topics,
                                           nvds_msgapi_subscribe_request_cb_t cb, void *user);
void msgapi_redis_do_work(NvDsMsgApiHandle h);
NvDsMsgApiErrorType msgapi_redis_disconnect(NvDsMsgApiHandle h);
#endif
#ifdef MAINSTREAM_HAVE_RABBITMQ
NvDsMsgApiHandle msgapi_amqp_connect(char *connection_str, nvds_msgapi_connect_cb_t connect_cb);
NvDsMsgApiErrorType msgapi_amqp_send(NvDsMsgApiHandle h, char *topic, const uint8_t *payload,
                                     size_t nbuf);
NvDsMsgApiErrorType msgapi_amqp_subscribe(NvDsMsgApiHandle h, char **topics, int num_topics,
                                          nvds_msgapi_subscribe_request_cb_t cb, void *user);
void msgapi_amqp_do_work(NvDsMsgApiHandle h);
NvDsMsgApiErrorType msgapi_amqp_disconnect(NvDsMsgApiHandle h);
#endif
#ifdef MAINSTREAM_HAVE_MOSQUITTO
NvDsMsgApiHandle msgapi_mqtt_connect(char *connection_str, nvds_msgapi_connect_cb_t connect_cb);
NvDsMsgApiErrorType msgapi_mqtt_send(NvDsMsgApiHandle h, char *topic, const uint8_t *payload,
                                     size_t nbuf);
NvDsMsgApiErrorType msgapi_mqtt_subscribe(NvDsMsgApiHandle h, char **topics, int num_topics,
                                          nvds_msgapi_subscribe_request_cb_t cb, void *user);
void msgapi_mqtt_do_work(NvDsMsgApiHandle h);
NvDsMsgApiErrorType msgapi_mqtt_disconnect(NvDsMsgApiHandle h);
#endif
#endif
