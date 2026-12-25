# Boundless libcoap native patches

Retain the supplied Runtime I/O and persistence hooks on the current native
baseline. Backport b710ccdd542c3d8d2f5b6c40d59d1938fcb208d3 to check bytes
before decoding extended token lengths. Adapt 2e995218f356d63070afee0517f3c89dd44a944e
so nonempty responses match MID and token; empty ACK/RST remain MID-only.
Preserve the runtime_replay OSCORE authentication-before-removal sequence.
Do not import newer queue, address or locking changes. Native PDU reset and
sendqueue token regressions pass with the complete CUnit suite on macOS arm64.

## Upstream fixes carried until the next release

Both are merged on upstream `develop` after v4.3.5b and not released; they
retire at the #852 rebase.

- Upstream commit 51a156f7 ("OSCORE: Don't read the option value before the
  length check"): `oscore_decode_option_value` read the first value byte of
  an empty, legal OSCORE option. `t_oscore_empty_option_reads_no_value`
  decodes an empty option ending an exactly sized heap buffer. The same
  decode, built with AddressSanitizer outside CUnit, reports a heap buffer
  overflow read without the fix and passes with it. Boundless reaches the
  decoder through every OSCORE-protected CoAP response, whose OSCORE option
  is empty unless it carries a Partial IV; the `protocols::coap`
  `independent_oscore_*` peer tests carry such responses to their operations.
- Upstream commit fcba0740 ("coap_option.c: Reject option delta > 65535"):
  an option delta that wrapped when narrowed could pass `next_option_safe`
  and reach dispatch. Such a PDU is now refused as malformed. Upstream's
  parse option #15-#17 tests cover the parser. In Boundless a UDP or DTLS
  datagram with such a delta is a dropped `malformed` connection event that
  completes no request (`src/protocols/coap/runtime.rs`,
  `an_option_delta_past_65535_is_a_dropped_malformed_datagram`); reliable
  transports discard it before dispatch.

## Controlled response association selection

Keep the original response code and options in message-layer mode.
The application selects whether an admitted response confirms Observe.
Use that selection when retaining the affected protected association and
advancing its full Partial IV order. Upstream block mode uses its own
Observe option and association rules.

## Streamed bodies that cannot complete (2026-10-03)

When blocks go to the application as they arrive (no single-body assembly),
libcoap must not restart a body whose ETag changed: the restart duplicates the
original request's method and options without its payload and sends it unasked,
and would splice a new representation onto blocks already delivered. Upstream
`develop` still restarts. The abandonment paths of a streamed Block2 body (ETag
change, a missing ETag, Content-Format change, block tracking overflow, and a
continuation request that cannot be built) instead report
`COAP_NACK_BODY_INCOMPLETE` to the nack handler with the request's own token,
acknowledge the block without passing it on, and request nothing more.
Failure to send the next block request follows the same path before delivery
of the current block. A non-observing exchange is released. An observation
keeps its state for its next notification. Single-body mode keeps upstream behavior. Regressions in
libcoap-rs drive the native client through supplied I/O:
`a_streamed_body_that_cannot_complete_fails_its_own_request_without_another`
(ETag change, Content-Format change, missing ETag; without this patch the restart
is sent) and `a_body_whose_blocks_outrun_tracking_fails_its_own_request_without_another`
(block tracking overflow; without it the block is delivered and nothing reported).
Both fail without the patch and pass with it on macOS arm64. A continuation
request that cannot be built fails only on allocation; one that cannot be sent
through supplied I/O stops the whole client first, so neither has a case of its
own. The complete CUnit suite (177 tests, 1387 assertions; it has no block
receive case) passes with OpenSSL DTLS, TCP and OSCORE on macOS arm64.

### Message-layer continuation decisions (Boundless #783)

Boundless opens a message-layer client. Its Book owns Block2 selection,
including observation and responder identity. Only COAP_RESPONSE_OK asks the
runtime for the next request. COAP_RESPONSE_ABANDON acknowledges a CON
without a fetch. COAP_RESPONSE_FAIL resets a separate CON. The supplied I/O
fixture in Boundless `coap/tests/message_layer.rs` checks all three decisions.

For ordinary native block handling restore upstream's immediate send in
`coap_handle_response_get_block` before calling the response handler. Remove
the pending request and receive-state pointers from the session. No callback
can veto that send, and no pending PDU needs release during cancellation or
session teardown. The streamed-body error handling above still prevents
replay. The controlled binding exercises the ETag and tracking failures.
Retransmission, shutdown and OSCORE handling are unchanged.

## OSCORE ID Context presence

RFC 8613 distinguishes an absent ID Context (CBOR nil in KDF info) from a
present empty byte string. Preserve that distinction in `compose_info`, the
compressed option encoder, and `oscore_find_context`: an explicitly empty KID
Context matches only a configured empty context. An omitted wire KID Context
remains optional for context lookup, including when a context is provisioned.
The existing quoted hex configuration accepts empty sender, recipient and
context IDs; callers must quote empty values.

`t_oscore_context_presence` exercises configuration, an independently calculated
HKDF-SHA-256 key, context selection and option roundtrip. On macOS arm64 with
OpenSSL, its six failing assertions on the previous pin all pass with this patch;
the complete CUnit suite passes (178 tests, 1406 assertions), including unchanged
RFC 8613 Appendix C vectors.

## Supplied-I/O TCP receive maximum (W11d)

A supplied-I/O client checks incoming reliable PDU lengths against its runtime
maximum. Applying the compile-time default as well rejected messages above
8 MiB + 256 bytes even when the embedding application allowed them. Clients
without supplied I/O retain the compile-time guard. The libcoap-rs regression
`supplied_tcp_pdu_uses_the_runtime_receive_maximum` supplies an independently
encoded TCP response above that default within the runtime maximum, and an
oversized response that must be refused before delivery.

## Received Reset target (W5-D7)

Expose an actual received datagram Reset before probe flags, the sendqueue or
blockwise state can change. The read-only classifier shares the queue match
with removal and the application-token resolver with `coap_check_update_token`;
internal ping, Q-Block and extended-token probes never name an application
request. A client-disabled build resolves a queued PDU's own token through the
no-op `coap_block_app_token` fallback, matching its unchanged token update.

`t_runtime_rst_classify` checks application, unmatched and all three probe
targets without changing the queue or probe state. The complete CUnit suite
passes on macOS arm64 with OpenSSL, TCP, OSCORE and Q-Block: 179 tests and 1432
assertions. The controlled-binding regressions
`a_reset_names_the_request_it_answers_before_its_nack`,
`a_reset_of_a_later_block2_block_names_the_application_token`,
`a_reset_of_a_later_block1_block_names_the_application_token` and
`an_unknown_reset_names_no_request` exercise the callback ordering and native
blockwise token restoration through supplied I/O.


## Controlled session setup and receive capacity

Upstream 851533c3 clears the expired timer in coap_io.c and allows the
blocking helper to establish with defaults. The controlled client uses
the I/O timer alone. Establishing there allowed CoAP connect to succeed
without the peer CSM. On expiry attempt Abort, then disconnect so the
open fails under RFC 8323 section 3.3. Keep the native timer, ordinary
helper, and earlier caller cancellation. The binding's silent-peer test
drives this timer through message-layer polling.

The controlled capacity snapshot exposes the locally advertised BERT
support independently. Boundless select_transfer uses it to admit a final
BERT reply even when the peer can receive only 32 bytes. The transmit
decision still uses both CSMs.

## Received reliable ending messages (W5-D7 remainder)

Upstream libcoap `851533c3`, `src/coap_net.c::handle_signaling`, disconnects
Release/Abort with COAP_NACK_RST without exposing the received PDU through its
public response, NACK or event handlers. `d23c5888` is fork history, not that
upstream basis. Extend the existing passive received hook with Session target
before the unchanged disconnect. Existing targets retain their numeric values.
CSM, Ping/Pong, token resolution, cancellation and close behavior are unchanged.

`t_received_signaling_precedes_disconnect` supplies independently encoded TCP
Release and Abort with no pending requests: the hook sees actual fields while
the session is established, and the session then disconnects. The binding's
`received_signaling_keeps_fields_and_peer_before_native_disconnect` exercises
that decoder with pending requests and checks received-before-NACK delivery.
Validation: macOS arm64/OpenSSL 3, CMake/CUnit focused test passes both
messages (34 assertions). Removing only this hook makes the same test fail;
restoring it passes again. The CSM and the ending PDU are two actual ingress
polls. The test runner uses CUnit's assertion-failure count as its exit status.
The binding's runtime-I/O checkpoint/consumer regressions pass (21 tests).

## A request that does not fit, typed (Boundless #770)

An embedding application that must tell a program that a request was not sent
because it does not fit needs libcoap's own size decision, not a copy of it: a
copy diverges wherever libcoap normalises the request first (it removes
Q-Block1 without Q-Block support, encodes a Request-Tag from a random counter in
as few bytes as it needs, reserves OSCORE overhead). Upstream refuses a request
that does not fit at three points, each with the bare 0 it also returns for
unrelated failures:

1. `coap_add_token` and `coap_add_option` (`src/coap_pdu.c`) return 0 when
   `coap_pdu_check_resize` cannot grow the PDU past its `max_size`, as they do
   when an allocation fails.
2. `coap_add_data_large_internal` (`src/coap_block.c`) logs "not enough space,
   even the smallest block does not fit (2)" and returns 0 when the room left
   for the body after the token, options, a response's Echo, OSCORE and the
   token pad is below 16 bytes and below the body.
3. The same function logs "(3)" and returns 0 when, after it adds Block1, Size1
   and a Request-Tag, that room is below one 16-byte block.

The same 0 also answers a PDU that already holds data, an OSCORE Proxy-Uri
rebuild that fails, an allocation, and a reliable session before its CSM
(`coap_client_delay_first`). Points 1 to 3 are unchanged.
`coap_add_data_large_runtime_request` is `coap_add_data_large_request` with an
out-parameter, `too_large`, that points 2 and 3 set; every other refusal leaves
it 0. `coap_pdu_runtime_used_size` returns a PDU's `used_size`, so the
application can measure a request it builds without a size bound when point 1
refuses it. Upstream has neither. Neither reports a room: libcoap knows the room
it normalised only at the step that refused.

The libcoap-rs regression
`a_request_is_refused_as_too_large_exactly_where_libcoap_refuses_it` drives each
route (whole body, split body, OSCORE, a short Block1 delta, a Q-Block1 option
libcoap removes, a body over 16 bytes refused at point 2) to libcoap's own
boundary: one option byte more is refused as too large and writes nothing, and
at the boundary the request is sent.

## Upstream ports for blockwise answers (Boundless CoAP stage 1)

Two upstream fixes, ported unchanged ahead of the next-release catch-up:

- `64d5eab7` ("Fix coap_check_send_need_lg_crcv() for requests only"): a NON
  or reliable DELETE answered with Block2 created no `lg_crcv`, and the empty
  ACK branch checked the response instead of the sent request, so the answer
  was dropped and the request never answered. Applied with `git cherry-pick`.
- `592b7bc1` ("Update the lg_crcv for each block"): a Block2 download was
  expired at `MAX_TRANSMIT_WAIT` after its request however fast its blocks
  arrived. The fork's `if (updated_block)` differs from upstream's (no
  `body_free`; the BERT condition), so the three lines were placed by hand at
  the start of that branch, as upstream places them.

Boundless reproduced both before the port (CoAP stage 1 design, runs at
`865feecf`); the binding's suite passes with them.

## Forget a batch of runtime tokens (Boundless CoAP stage 1, F7)

`coap_session_forget_runtime_tokens` replaces the single-token
`coap_session_forget_runtime_token`. Forgetting an in-flight CON removed it from
the send queue and lowered `con_active`, but nothing released the delay queue:
a request delayed behind it (NSTART 1) was sent only when another exchange
completed. Upstream's own token cancellation, `coap_cancel_all_messages`
(`src/coap_net.c`), flushes the delay queue through `coap_session_connected`
after lowering `con_active`; the forget now does the same, once, after every
listed token's queued messages, associations and block state are removed. A
caller ending several requests passes all their tokens, so the release cannot
send a request that is itself being forgotten. The release runs only on an
unreliable session (NSTART governs only UDP and DTLS), so a partly written
stream head is never restarted. A batch whose token matches a partly written
delay-queue head is refused whole, as the single-token call was.

Regressions (libcoap-rs): `forgetting_an_in_flight_con_sends_the_request_delayed_behind_it`
and `forgetting_several_requests_at_once_sends_none_of_them`. Both fail with
the release disabled and pass with it on macOS arm64.

## A Reset frees an NSTART slot only for a CON (Boundless CoAP stage 1)

`coap_dispatch`'s Reset branch lowered `con_active` and flushed the delay queue
before it looked for the reset message. A Reset to a NON, which is never
queued, then freed another request's slot, and a delayed CON was sent while
another CON was still outstanding, against NSTART 1. Boundless sends its
deregistration notice as a NON, so a peer's Reset to it made this routine. The
branch now extracts the node after its existing classification and
`runtime_received` callback, and lowers `con_active` and flushes only when it
removed one: only CONs enter the send queue, as the ACK branch already assumes
(`if (sent && session->con_active)`). Upstream develop (`68849057`) still
decrements before the lookup; the change is proposable upstream.

Regression (libcoap-rs): `a_reset_for_a_non_frees_no_nstart_slot`, with a NON,
an outstanding CON B and a delayed CON C: a Reset for the NON leaves C delayed
until B is answered. It fails without the change and passes with it on macOS
arm64.

## One bodyless deregistration notice under runtime I/O (Boundless CoAP stage 1)

Boundless ends an observation locally at deregistration and forgets its native
state in the same step (owner decision, 2026-11-17). Upstream
`coap_cancel_observe_lkd` re-sends the registration with Observe 1 and the
whole body: a FETCH whose body needs Block1 is uploaded again in an `lg_xmit`
that starts on `obs_token[0]` and goes on with counter tokens from the state
base. That upload outlived the forget (its application token is the Echo token
when the registration was resent with Echo), and a late 2.31 sent the next
cancellation block for an ended observation.

With `context->runtime_read` set, `coap_cancel_observe_lkd` now calls
`runtime_cancel_observe`: one message, the registration's method and options
without its payload and without Block1, Size1 and Q-Block1, with Observe 1, on
`obs_token[obs_token_cnt - 1]` when set, otherwise upstream's own selection
(`obs_token[0]`, else the application token). It is sent with
`coap_send_internal`, as upstream sends its cancellation, and builds no
`lg_xmit`. Without `runtime_read` upstream's code runs unchanged, so ordinary
libcoap clients keep the re-upload. The method follows node-coap (the same
method, no body); go-coap and Californium send GET, which a FETCH-only libcoap
resource answers 4.05 before cancellation is reached.

What this gives up, accepted as best effort (owner decision, 2026-11-17): the
notice's token can miss the one the peer registered (a final Block1 block or a
protected OSCORE registration resent with Echo saves no token; a multi-block
FETCH re-registered through Echo saves its new token at index 0), and a
libcoap server can no longer match a bodyless FETCH through its body-keyed
request cache. The peer then keeps notifying until a Reset or the connection's
end. Upstream's Echo and OSCORE token tracking is untouched, so the catch-up's
fixes there (for example `beb92454`) reach the notice.

Regressions (libcoap-rs) assert the notice on the wire:
`a_get_observation_is_deregistered_by_one_bodyless_non_on_its_token`,
`a_get_observation_resent_with_echo_is_deregistered_on_the_echo_token`,
`an_observation_re_registered_through_echo_on_a_continuation_is_deregistered_on_the_new_token`
(a NON GET established by a Block2 first block, its continuation answered 4.01
Echo, re-registered on a new token) and
`a_multi_block_fetch_observation_is_deregistered_by_one_bodyless_fetch_on_its_final_block_token`
(a three-block FETCH; a late 2.31 continues no upload).
`a_fetch_whose_final_block_was_resent_with_echo_gets_one_bodyless_notice`
asserts one bodyless notice only. Without the patch the two FETCH cases fail
(the body is re-uploaded) and the three GET cases pass, since a single-message
registration's notice equals upstream's but for the body. All pass with it on
macOS arm64; the binding's full runtime-I/O suite (43 tests) and strict Clippy
pass.

## Discharge a CON detached by response dispatch

Upstream v4.3.5b detaches a same-MID NON response's matching CON before
the separate-response path can find it to release credit. Its ACK and Reset
arms release credit directly. Release an actual detached datagram CON once
through the receive-dispatch helper, leaving the unlink itself neutral.
Preserve the detached node for callback correlation and the ordinary
pre-authentication OSCORE path. The supplied runtime's admitted protected
CON/NON paths can also arrive with an already detached node. Token-wide
cancellation still owns nodes left in the queue.

Boundless regression: `separate_non_releases_con_credit_for_the_next_send`
drives same- and different-MID separate NON responses and a Block2
continuation at NSTART=1, then completes a sibling request.

## Admit supplied datagram ACKs and Resets before changing exchanges

Upstream v4.3.5b can unlink an exchange before rejecting a request-code ACK
or invalid-class datagram. It also permits a coded piggybacked ACK through
dispatch when no queued CON matched. The supplied client checks the received
type, code, options and applicable token size first. An ACK needs the
session's peer and a queued CON with the same MID. A coded ACK also needs
the same wire token. An empty ACK keeps its MID-only match. A Reset must
be Empty, including at parse failure, before any Reset classification.
An invalid CON can still receive a Reset, with no request-specific NACK.
A separate response retains its token-based dispatch. The inner OSCORE
datagram goes through the same checks before it can change its association.
Ordinary libcoap dispatch keeps its upstream path.

Boundless #863. The native test
`t_runtime_raw_ack_requires_matching_con` exercises a Block2 ACK without
native block processing. The Boundless regression
`invalid_datagram_replies_leave_the_con_for_its_genuine_answer` checks
malformed ACK, Reset, CON and NON, then the genuine answer and a sibling.

## Initial CON acquires its retransmission holder before the write

Upstream v4.3.5b writes and consumes NSTART credit before allocating the
node for an initial direct datagram CON. Allocation failure returns an
invalid MID and leaves no queued owner for that credit. Prepare the node
and timer after the existing delay checks, before the write. On acceptance,
install the same node. A failed write frees it and its PDU with no credit.
The delay path still allocates or moves its own node, and retransmission
retains the original node. The direct entry also serves the encrypted PDU.

The opt-in test build can refuse the next initial direct CON allocation
on one context. Boundless's `initial_con_without_a_holder_sends_nothing`
checks the Program's send error, absence of the refused request on the wire
and the next CON's successful response with no other packet to free credit.

## Controlled OSCORE response admission and Echo ownership

Upstream v4.3.5b reduces the Partial IV to the wire Observe serial and
changes association state before all inner message validation. Its Echo
path cancels by token, then decrements CON credit again and consumes the
challenge even when it cannot retry. For supplied clients, admit the
authenticated inner response after durable replay and before association
mutation. Reuse the native PDU format parser on the authenticated inner bytes,
including options that OSCORE rewrites during reconstruction. Keep the
confirmed registration's full Partial IV watermark.
Discharge only actual detached nodes. Prepare the block-mode Echo retry
while the original dispatch is intact. If preparation cannot produce a
retry, ordinary dispatch delivers the peer's 4.01. The controlled OSCORE
association keeps the application token of a native Block1 alias so the
response callback and the existing forget batch can still find its owner
after block expiry. A prepared retry's send refusal reports the original
request's native send failure. A consumed challenge counts against its old nonce only. The retry’s
new nonce has its own response slot, including on a reused wire token. Prepare a continuation's exact saved chunk,
since the receive template may hold the upload's first block. Upstream
ignores the payload-copy result when saving that PDU. An incomplete copy
is discarded for the controlled block client, while the security
association and the original send stay valid. A later admitted Echo
challenge delivers 4.01 through the existing unavailable-retry path.
Keep the ordinary OSCORE and Appendix B.2 paths.

Boundless's `independent_oscore_inner_admission_order_and_echo_disposition`
covers authenticated malformed ACK, absent initial IV, stale and
malformed terminal responses, native receive-state expiry, the aliased
Block1 answer after both block records expire, and retry send refusal.
The test-only expiry hook runs the real native sweeps.
Boundless's `independent_oscore_block1_echo_and_inner_option_format`
checks the peer's exact reassembled upload and nonce-bound retry answer,
and keeps a live Block2 body and observation usable after malformed options.
Boundless's `independent_oscore_echo_answers_when_the_retry_copy_cannot_fit`
exhausts the Command memory budget while Rust prepares the Echo retry.
It verifies delivery of the peer's 4.01 without a retry on the wire.
This path does not exercise the native snapshot copy refusal.

## Controlled close notices hand off before native release (#795)

Upstream v4.3.5b sends Observe cancellations during session destruction
through ordinary native output admission. A reliable notice can go to the
delay queue when WANT_WRITE was already set, then disappear when that same
destructor frees the queue. The controlled explicit pre-release step reuses
the bodyless notice builder, refuses a partial native stream frame, and
requires a full supplied write. Like the base destructor, it continues after
an isolated builder refusal. It reports that refusal separately from a
failed write or unusable stream, so the pump can drain accepted output.
It leaves wholly unwritten ordinary frames for disposal and suppresses
duplicate notices in the destructor. Native
DTLS shutdown output stays with the ordinary release callback.

Boundless's `disconnect_hands_off_the_notice_after_admitted_frames`
drives a previously deferred native frame and verifies ordered handoff.
`disconnect_bounds_native_notice_behind_a_blocked_tcp_write` exercises
the same attempt with the caller's cancellation and earlier deadline.

Boundless's `disconnect_drains_other_output_after_a_notice_build_refusal`
checks the refusal, a second eligible notice and earlier accepted output.

## Application-owned blocks over supplied message I/O

The regular controlled client uses libcoap's block mode. That mode can
synthesize Block2 fetches itself and constructs a large receive record
after an Empty ACK, even when the application should own the entire
transfer. An opted-in supplied client keeps only the native message
exchange. It uses a non-pumping capacity snapshot and ends setup on
missing CSM at the I/O timer. CSM options accumulate in
either order, including the peer maximum before the blockwise bit. The
owner can use native optional Request-Tag insertion, preserving the two
pinned insertion sites and the wrapping, minimal-width counter.

The ordinary client dispatches valid messages to the application after
its message and OSCORE association effects. In the opted-in client a
response is selected after matching coded ACKs and, for OSCORE, after
authentication, inner admission and the read-only sequence comparison.
An ignored response leaves the queued message and association in place.
Empty message controls still use native dispatch.

Boundless regression: `supplied_message_layer_dispatches_only_an_admitted_block_head`
checks that a wrong-MID piggybacked answer does not release NSTART, the
genuine answer releases it once, and the raw response owns no automatic
Block2 fetch.

## Supplied message-layer writes and inline continuations

The native writer keeps its own queues and retransmission timers. A native
poll can otherwise select a delayed or due PDU before the supplied caller
withdraws it. The opted-in path carries its wire token and destination through
the direct, delay, stream and DTLS write paths. Eligibility is checked before
the native action and again where bytes enter supplied I/O. An eligibility
veto retains the native holder without charging another CON or counting a
retry. The caller forgets that holder and resumes the same queue. Ordinary
clients retain their native send behavior.

The native block layer can send a continuation before dispatch of the next
frame. Preserve that ordering for one application-supplied continuation,
after the response handler returns and any selected token is withdrawn.
Protected Echo can keep its ACK-before-retry order.

The Boundless regression
`supplied_message_layer_dispatches_only_an_admitted_block_head` also drives
a final-write veto after a genuine ACK released NSTART, then forgets the
vetoed node and observes the next live CON without another input.

## Selected observation notice handoff

A valid result from ordinary native send can name a frame still in the
delay queue. Exact retirement would discard that frame. The opted-in
client can instead require a direct handoff. Explicit deregister refuses
behind an older frame or a full supplied queue. Close can bypass unwritten
older frames using the existing bounded output callback. Both refuse behind
a partial frame. A stale WANT_WRITE bit without a holder does not refuse a
direct handoff. Boundless exercises all three explicit-deregister conditions
in `supplied_message_layer_notice_reports_handoff_and_preserves_older_frame_order`.

The message-layer issue path receives the negotiated frame budget and the
pinned OSCORE overhead independently. Response admission can acknowledge an
already handled notification or reset an unmatched confirmable response,
without taking request credit in either case. The old handler decides this
only after response dispatch. The direct Close notice path shares the
existing one-notice fault hook.

Witnesses are the CoAP supplied-message-layer tests, the controlled
Block1/Block2 peers and the observation and bounded-close package tests.

For adapter-authored continuations, expose the ordinary Echo insertion helper.
Use the pin's insertion order and intermediate size check, including a
following zero-length Request-Tag whose delta header can shrink. Preserve
the native wrapping tag counter. The UDP wrap witness uses the real constructor,
reuses an empty tag while another operation is live, and reads all 4,097 blocks.

## Reliable sizing after OSCORE and malformed Block2 heads

At the pin, libcoap checks the initial large-request reserve before
protecting the PDU. Its OSCORE encoder can grow the PDU without checking
the peer CSM, and its Block2 layer converts a short, ordinary non-final
block to 4.02 before application dispatch. The message-layer client checks
the encoded OSCORE frame before saving its association. Reliable protected
continuations run that preparation before taking the challenge or replacing
the old attempt. A refused candidate may spend a sender sequence number.
It leaves no candidate association and sends nothing. The selected short
head reaches application dispatch as 4.02 without confirming Observe.

Boundless's `reliable_oscore_checks_reserved_admission_and_the_complete_ciphertext`
checks the initial reserve and a real protected TCP frame against CSM.
`short_block2_head_publishes_bad_option_and_never_fetches` checks the code,
accepted prefix and absence of a fetch at a UDP peer.

## OpenSSL DTLS opening exhaustion

Upstream's OpenSSL timer disconnects with TLS_FAILED for both libcoap retry
exhaustion and a negative DTLSv1_handle_timeout. The close callback also
occurs during ordinary native release and close_notify. Notify the existing
event handler of opening exhaustion only at libcoap's retry limit or with
OpenSSL's SSL_R_READ_TIMEOUT_EXPIRED from the current invocation. Other fatal
retransmit errors signal DTLS_ERROR before the existing teardown. Keep ordinary
native close and release behavior. Boundless consumes the event in the
Controlled CoAP adapter. Its independent TinyDTLS peer exercises successful and
wrong-key openings.

### Supplied client control backlog and inbound OSCORE custody

Upstream `coap_session_delay_pdu` can append another delayed control PDU
when a reliable write accepts zero bytes. Signaling callers can discard send
status. In the supplied message layer the single append checks for 16
queued non-application PDUs before allocating or moving a node. The refusal
reports a private capacity event on the supplied session. Application
attempts retain their existing retirement owner and credit accounting.

Upstream creates or refreshes a request-side OSCORE association in the
session token table before authenticated decode completes. A suppressed
reply skips the encoder's removal. The supplied client passes a detached
association from authenticated decode to the synchronous response sender.
Dispatch cleanup owns it through success, a suppressed reply or a failed
send. Delayed output owns the ciphertext. Equal outbound tokens keep their
own associations. The ordinary server continues to keep exchange state in
its existing owner.

The four RFC 8613 decryption calls in `tests/test_oscore.c` pass NULL for
the optional inbound association output added in 2117bd7e. These CUnit
vectors exercise ordinary decryption and leave the association with the
session. The supplied client tests below exercise detached custody.

The binding's `supplied_control_backlog_drains_at_its_limit_and_refuses_the_next_pdu`
and `supplied_oscore_inbound_reply_keeps_no_token_and_preserves_the_outbound_exchange`
passed on Windows x64 with these source changes. They check drain and refusal
with an independently admitted application PDU, plus answered, suppressed
and unauthenticated inbound OSCORE requests with a live outbound exchange.

The upstream v4.3.5b response callback receives native-decoded results after
libcoap's Observe processing. Boundless's supplied control layer makes the
Book's selected admission authoritative before continuation or registration.
The supplied callback's accepted-head indication alone extends an OSCORE
association as an observation. Keep upstream's normal response processing
and ACK/Reset decisions for callers outside the supplied message layer.
The Boundless CoAP transfer pipeline drives the preserved raw response code,
stale Observe handling, Block2 tail failures and OSCORE association lifetime.

### Measured supplied application requests

Upstream v4.3.5b chooses its initial Block1 allowance with a reserve for
possible Echo and security overhead. Its OSCORE encoder takes the sender
nonce before discovering the complete encoded frame. Keep those decisions
in the ordinary libcoap client and server. The supplied client first stages
the final options, previews its optional tag and measures the actual
transport PDU. The protected path uses the encoder's same inner and outer
partition, Partial IV encoder, AEAD tag and frame header. A refused layout
measures payload extent before copying the Body. It retains the
selected layout through the one dispatch and validates its sequence before
taking the nonce. Failed sizing owns neither an association nor a tag
advance. The original send and nonce persistence paths still own failures
after selection. Boundless selects a fitting whole request or first block
before enrolling it in the CoAP Book.

Boundless `5e860b0c6d51` passed all 193 CoAP module tests on Windows x86-64
with libcoap `e2624674e429` and binding `07f775bcee3d`. On macOS arm64 the
same implementation passed the independent protected Observe, Echo and
classic upload cases. The peer runner's source check reported a generated
declaration update during the run. The protocol tests reported zero failures.

## Outer Block2 on the controlled OSCORE client

Upstream dispatch decrypts an OSCORE response immediately. A fragment
cannot authenticate alone. Expose the protected request options at final
encoding and supply outer blocks to the controlled client before decrypt.
Boundless runtime/transfer/outer.rs retains the charged assembly and
selects a clear fetch or a complete encrypted envelope. Native code checks
ACK identity and settles accepted fragments. A fetch uses application
output and its normal cancellation check without another nonce. Dispatch
authenticates the replacement once under the original token, preserving
the first type for the application without settling the ACK twice.
Ordinary libcoap, transport timeouts and retry policy are unchanged.

The supplied OSCORE exchange regression checks an empty clear fetch, one
live association and authenticated delivery after a replacement block.
The consumer exercises split ciphertext, inner block progress, corruption,
cumulative overflow and cancellation before the fetch write.

## Reliable Pong tokens (Boundless #2431)

Backport [obgm/libcoap #2306](https://github.com/obgm/libcoap/pull/2306),
merged as 2854f60862b1eceb11b945ec15418416fd9799e6. Retire the backport
when the selected release contains that fix. In 4.3.5b handle_signaling
sends Custody with no token, so peers cannot match nonempty Pings on
Boundless supplied TCP or TLS streams. Reserve the encoded token size plus
Custody and copy the actual token (RFC 8323 §5.4). Keep the existing Ping
callback and send path. As with allocation failure, send nothing if copying
fails and release the unsent PDU.

Use this base's callback, option, session data and context lock interfaces.
There is no WebSocket CSM capture helper here. tests/test_session.c
t_session_pong_token captures the dispatched Pong for empty, ordinary and
extended tokens and checks Custody.

## Callbacks that wait run without the global lock (Boundless #3376)

libcoap has one lock for the process, and each Boundless connection is one
context on its own thread. Four supplied callbacks can wait: the certificate
check, the OSCORE replay save, the OSCORE sequence save, and a write, which
waits for output room while the connection is released. The patches called
them with the lock held, so every other context waited too. Call them through
upstream's `coap_lock_callback_ret_release`, as response admission already is.

Nothing in the context needs checking again afterwards. Only its owner thread
may use it, and that thread is in the callback. The other callbacks do not
wait and keep the lock. `save_seq_num_func` belongs to upstream, which holds
the lock while calling it. That stays for contexts without supplied I/O, which
several threads may share. Upstream's failure paths are unchanged: a refused
save or certificate, and a failed or deferred write, return as before.

The libcoap-rs test `a_waiting_callback_leaves_other_clients_running` holds
each callback until another client has finished an exchange. Boundless repeats
it through its own connections in `protocols::coap::tests::shared_lock`.
