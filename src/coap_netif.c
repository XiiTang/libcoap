/*
 * coap_netif.c -- Netif functions for libcoap
 *
 * Copyright (C) 2023-2025 Jon Shallow <supjps-libcoap@jpshallow.com>
 *
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * This file is part of the CoAP library libcoap. Please see README for terms
 * of use.
 */

/**
 * @file coap_netif.c
 * @brief CoAP Netif handling functions
 */

#include "coap3/coap_libcoap_build.h"
#include "coap3/coap_session_internal.h"

int
coap_context_set_runtime_io(coap_context_t *ctx, void *data,
                            coap_runtime_read_t read, coap_runtime_write_t write,
                            size_t maximum_pdu) {
  if (!ctx || !read || !write || maximum_pdu < 64 || ctx->sessions)
    return 0;
  ctx->runtime_io = data;
  ctx->runtime_read = read;
  ctx->runtime_write = write;
  ctx->runtime_maximum_pdu = maximum_pdu;
  return 1;
}
int
coap_context_set_runtime_message_layer(coap_context_t *ctx) {
  if (!ctx->runtime_read)
    return 0;
  coap_context_set_block_mode(ctx, 0);
  ctx->runtime_message_layer = 1;
  return 1;
}

void
coap_context_set_runtime_csm_timeout_ms(coap_context_t *ctx, uint16_t ms) {
  if (ctx->runtime_message_layer && ms != 0)
    ctx->csm_timeout_ms = ms;
}

void
coap_context_set_runtime_outer(coap_context_t *ctx, coap_runtime_outer_t outer) {
  ctx->runtime_outer = outer;
}

void
coap_context_set_runtime_admit_response(coap_context_t *ctx,
                                        coap_runtime_admit_response_t admit) {
  ctx->runtime_admit_response = admit;
}

void
coap_context_set_runtime_application_output(coap_context_t *ctx,
    coap_runtime_preflight_t preflight, coap_runtime_application_write_t write) {
  ctx->runtime_preflight = preflight;
  ctx->runtime_application_write = write;
}

void
coap_context_set_runtime_continuation(coap_context_t *ctx,
    coap_runtime_continue_t continuation,
    coap_runtime_continue_result_t result) {
  ctx->runtime_continue = continuation;
  ctx->runtime_continue_result = result;
}

void
coap_pdu_set_runtime_destination(coap_pdu_t *pdu, const coap_address_t *peer) {
  pdu->runtime_destination = *peer;
  pdu->runtime_application = 1;
}

static ssize_t
coap_runtime_write(coap_session_t *session, const uint8_t *data, size_t length,
                   int datagram) {
  coap_context_t *ctx = session->context;
  const coap_pdu_t *pdu = session->runtime_writing;
  ssize_t written;

  /* The DTLS BIO also sends alerts and handshake records. They do not
   * belong to the application attempt that entered SSL_write. */
  if (pdu && ctx->runtime_application_write &&
      (session->proto != COAP_PROTO_DTLS || (length && data[0] == 23))) {
    written = ctx->runtime_application_write(ctx->runtime_io, data, length,
                &pdu->actual_token, &pdu->runtime_destination, datagram);
    if (written == COAP_RUNTIME_WRITE_VETO) {
      session->runtime_write_veto = 1;
      /* In DTLS this follows the normal BIO retry path. The vendored
       * OpenSSL DTLS record writer drops the unwritten datagram. */
      return 0;
    }
    return written;
  }

  return ctx->runtime_write(ctx->runtime_io, data, length,
                            datagram ? &session->addr_info.remote : NULL);
}

void coap_context_set_runtime_received(coap_context_t *ctx, coap_runtime_received_t received) {
  ctx->runtime_received = received;
}
void coap_context_set_runtime_alert(coap_context_t *ctx, coap_runtime_alert_t alert) {
  ctx->runtime_alert = alert;
}
void coap_context_set_runtime_verify(coap_context_t *ctx, coap_runtime_verify_t verify) {
  ctx->runtime_verify = verify;
}
void coap_context_set_runtime_replay(coap_context_t *ctx, coap_runtime_replay_t replay) {
  ctx->runtime_replay = replay;
}

/*
 * return 1 netif still in use.
 *        0 netif no longer available.
 */
int
coap_netif_available(coap_session_t *session) {
  return session->sock.flags != COAP_SOCKET_EMPTY;
}

#if COAP_SERVER_SUPPORT
/*
 * return 1 netif still in use.
 *        0 netif no longer available.
 */
int
coap_netif_available_ep(coap_endpoint_t *endpoint) {
  return endpoint->sock.flags != COAP_SOCKET_EMPTY;
}

int
coap_netif_dgrm_listen(coap_endpoint_t *endpoint,
                       const coap_address_t *listen_addr) {
  if (!coap_socket_bind_udp(&endpoint->sock, listen_addr,
                            &endpoint->bind_addr)) {
    return 0;
  }
  endpoint->sock.flags |= COAP_SOCKET_NOT_EMPTY | COAP_SOCKET_BOUND | COAP_SOCKET_WANT_READ;
  return 1;
}
#endif /* COAP_SERVER_SUPPORT */

#if COAP_CLIENT_SUPPORT
int
coap_netif_dgrm_connect(coap_session_t *session, const coap_address_t *local_if,
                        const coap_address_t *server, int default_port) {
  if (session->context->runtime_read) {
    session->addr_info.remote = *server;
    if (local_if) session->addr_info.local = *local_if;
    session->sock.fd = COAP_INVALID_SOCKET;
    session->sock.flags = COAP_SOCKET_NOT_EMPTY | COAP_SOCKET_CONNECTED | COAP_SOCKET_WANT_READ;
    if (coap_is_mcast(server)) {session->sock.flags |= COAP_SOCKET_MULTICAST; session->sock.mcast_addr = *server;}
    return 1;
  }
  if (!coap_socket_connect_udp(&session->sock, local_if, server,
                               default_port,
                               &session->addr_info.local,
                               &session->addr_info.remote)) {
    return 0;
  }
  return 1;
}
#endif /* COAP_CLIENT_SUPPORT */

/*
 * dgram
 * return +ve Number of bytes written.
 *         -1 Error error in errno).
 *         -2 ICMP error response
 */
ssize_t
coap_netif_dgrm_read(coap_session_t *session, coap_packet_t *packet) {
  ssize_t bytes_read;
  int keep_errno;

  if (session->context->runtime_read) {
    session->sock.flags &= ~COAP_SOCKET_CAN_READ;
    packet->addr_info = session->addr_info;
    bytes_read = session->context->runtime_read(session->context->runtime_io,
                  packet->payload, packet->length, &packet->addr_info.remote);
    if (bytes_read >= 0) packet->length = (size_t)bytes_read;
    if (bytes_read > 0) session->addr_info.remote = packet->addr_info.remote;
    return bytes_read;
  }
  bytes_read = coap_socket_recv(&session->sock, packet);
  keep_errno = errno;
  if (bytes_read == -1) {
    coap_log_debug("*  %s: netif: failed to read %zd bytes (%s) state %d\n",
                   coap_session_str(session), packet->length,
                   coap_socket_strerror(), session->state);
    errno = keep_errno;
  } else if (bytes_read > 0) {
    coap_ticks(&session->last_rx_tx);
    memcpy(&session->addr_info, &packet->addr_info,
           sizeof(session->addr_info));
    coap_log_debug("*  %s: netif: recv %4zd bytes\n",
                   coap_session_str(session), bytes_read);
  }
  return bytes_read;
}

#if COAP_SERVER_SUPPORT
/*
 * dgram
 * return +ve Number of bytes written.
 *         -1 Error error in errno).
 *         -2 ICMP error response
 */
ssize_t
coap_netif_dgrm_read_ep(coap_endpoint_t *endpoint, coap_packet_t *packet) {
  ssize_t bytes_read;
  int keep_errno;

  bytes_read = coap_socket_recv(&endpoint->sock, packet);
  keep_errno = errno;
  if (bytes_read == -1) {
    coap_log_debug("*  %s: netif: failed to read %zd bytes (%s)\n",
                   coap_endpoint_str(endpoint), packet->length,
                   coap_socket_strerror());
    errno = keep_errno;
  } else if (bytes_read > 0) {
    /* Let the caller do the logging as session available by then */
  }
  return bytes_read;
}
#endif /* COAP_SERVER_SUPPORT */

/*
 * dgram
 * return +ve Number of bytes written.
 *         -1 Error error in errno).
 */
ssize_t
coap_netif_dgrm_write(coap_session_t *session, const uint8_t *data,
                      size_t datalen) {
  ssize_t bytes_written;
  int keep_errno;

  coap_socket_t *sock = &session->sock;
#if COAP_SERVER_SUPPORT
  if (sock->flags == COAP_SOCKET_EMPTY) {
    assert(session->endpoint != NULL);
    sock = &session->endpoint->sock;
  }
#endif /* COAP_SERVER_SUPPORT */

  if (session->context->runtime_write)
    return coap_runtime_write(session, data, datalen, 1);
  bytes_written = coap_socket_send(sock, session, data, datalen);
  keep_errno = errno;
  if (bytes_written <= 0) {
    coap_log_debug("*  %s: netif: failed to send %zd bytes (%s) state %d\n",
                   coap_session_str(session), datalen,
                   coap_socket_strerror(), session->state);
    errno = keep_errno;
  } else {
    coap_ticks(&session->last_rx_tx);
    if (bytes_written == (ssize_t)datalen)
      coap_log_debug("*  %s: netif: sent %4zd bytes\n",
                     coap_session_str(session), bytes_written);
    else
      coap_log_debug("*  %s: netif: sent %4zd of %4zd bytes\n",
                     coap_session_str(session), bytes_written, datalen);
  }
  return bytes_written;
}

#if !COAP_DISABLE_TCP
#if COAP_SERVER_SUPPORT
int
coap_netif_strm_listen(coap_endpoint_t *endpoint,
                       const coap_address_t *listen_addr) {
  if (!coap_socket_bind_tcp(&endpoint->sock, listen_addr,
                            &endpoint->bind_addr)) {
    return 0;
  }
  endpoint->sock.flags |= COAP_SOCKET_NOT_EMPTY | COAP_SOCKET_BOUND |
                          COAP_SOCKET_WANT_ACCEPT;
  return 1;
}

int
coap_netif_strm_accept(coap_endpoint_t *endpoint, coap_session_t *session, void *extra) {
  if (!coap_socket_accept_tcp(&endpoint->sock, &session->sock,
                              &session->addr_info.local,
                              &session->addr_info.remote, extra)) {
    return 0;
  }
  session->sock.flags |= COAP_SOCKET_NOT_EMPTY | COAP_SOCKET_CONNECTED |
                         COAP_SOCKET_WANT_READ;
  return 1;
}
#endif /* COAP_SERVER_SUPPORT */

#if COAP_CLIENT_SUPPORT
int
coap_netif_strm_connect1(coap_session_t *session,
                         const coap_address_t *local_if,
                         const coap_address_t *server, int default_port) {
  if (session->context->runtime_read) {
    session->addr_info.remote = *server;
    if (local_if) session->addr_info.local = *local_if;
    session->sock.fd = COAP_INVALID_SOCKET;
    session->sock.flags = COAP_SOCKET_NOT_EMPTY | COAP_SOCKET_CONNECTED | COAP_SOCKET_WANT_READ;
    if (coap_is_mcast(server)) {session->sock.flags |= COAP_SOCKET_MULTICAST; session->sock.mcast_addr = *server;}
    return 1;
  }
  if (!coap_socket_connect_tcp1(&session->sock, local_if, server,
                                default_port,
                                &session->addr_info.local,
                                &session->addr_info.remote)) {
    return 0;
  }
  return 1;
}

int
coap_netif_strm_connect2(coap_session_t *session) {
  if (session->context->runtime_read) return 1;
  if (!coap_socket_connect_tcp2(&session->sock,
                                &session->addr_info.local,
                                &session->addr_info.remote)) {
    return 0;
  }
  return 1;
}
#endif /* COAP_CLIENT_SUPPORT */

/*
 * strm
 * return >=0 Number of bytes read.
 *         -1 Error (error in errno).
 */
ssize_t
coap_netif_strm_read(coap_session_t *session, uint8_t *data, size_t datalen) {
  if (session->context->runtime_read) {
    session->sock.flags &= ~COAP_SOCKET_CAN_READ;
    return session->context->runtime_read(session->context->runtime_io, data, datalen, NULL);
  }
  ssize_t bytes_read = coap_socket_read(&session->sock, data, datalen);
  int keep_errno = errno;

  if (bytes_read >= 0) {
    coap_log_debug("*  %s: netif: recv %4zd bytes\n",
                   coap_session_str(session), bytes_read);
  } else if (bytes_read == -1 && errno != EAGAIN) {
    coap_log_debug("*  %s: netif: failed to receive any bytes (%s) state %d\n",
                   coap_session_str(session), coap_socket_strerror(), session->state);
    errno = keep_errno;
  }
  return bytes_read;
}

/*
 * strm
 * return +ve Number of bytes written.
 *         -1 Error (error in errno).
 */
ssize_t
coap_netif_strm_write(coap_session_t *session, const uint8_t *data,
                      size_t datalen) {
  if (session->context->runtime_write) {
    ssize_t n = coap_runtime_write(session, data, datalen, 0);
    if (n < (ssize_t)datalen) session->sock.flags |= COAP_SOCKET_WANT_WRITE;
    else session->sock.flags &= ~COAP_SOCKET_WANT_WRITE;
    session->sock.flags &= ~COAP_SOCKET_CAN_WRITE;
    return n;
  }
  ssize_t bytes_written = coap_socket_write(&session->sock, data, datalen);
  int keep_errno = errno;

  if (bytes_written <= 0) {
    coap_log_debug("*  %s: netif: failed to send %zd bytes (%s) state %d\n",
                   coap_session_str(session), datalen,
                   coap_socket_strerror(), session->state);
    errno = keep_errno;
  } else {
    coap_ticks(&session->last_rx_tx);
    if (bytes_written == (ssize_t)datalen)
      coap_log_debug("*  %s: netif: sent %4zd bytes\n",
                     coap_session_str(session), bytes_written);
    else
      coap_log_debug("*  %s: netif: sent %4zd of %4zd bytes\n",
                     coap_session_str(session), bytes_written, datalen);
  }
  return bytes_written;
}
#endif /* COAP_DISABLE_TCP */

void
coap_netif_close(coap_session_t *session) {
  if (session->context->runtime_read) {
    session->sock.flags = COAP_SOCKET_EMPTY;
    return;
  }
  if (coap_netif_available(session))
    coap_socket_close(&session->sock);
}

#if COAP_SERVER_SUPPORT
void
coap_netif_close_ep(coap_endpoint_t *endpoint) {
  coap_socket_close(&endpoint->sock);
}
#endif /* COAP_SERVER_SUPPORT */
