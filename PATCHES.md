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

## Supplied transfers (Boundless #3661)

The controlled client uses the message layer exclusively. The caller owns
Block1, Block2, Echo retries and observation notices. Native block splitting,
reassembly and automatic cancellation are outside this interface. The driver
tests in coap/tests/transfer_pipeline.rs and coap/tests/message_layer.rs cover
continuations, admission and notice handoff.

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

Report a received Reset before removing its queued CON. The queued
wire token identifies the attempt in the caller. Internal probes are
classified separately. See t_runtime_rst_classify and the binding tests
a_reset_names_the_request_it_answers_before_its_nack and an_unknown_reset_names_no_request.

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

## Forget a batch of runtime tokens

Remove the supplied wire tokens from the send queue, delayed writes and
OSCORE associations before the caller resumes output. Reject the batch
if it would discard a partially written frame. Upstream cancellation can
flush delayed output immediately and send another message being withdrawn.
The binding tests forgetting_an_in_flight_con_sends_the_request_delayed_behind_it
and forgetting_several_requests_at_once_sends_none_of_them check both cases.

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
The caller handles Echo using the attempt token and retained request.
The two native block-only backports 64d5eab7 and 592b7bc1 are retired.
Ordinary block transfers use upstream handling of DELETE and receive expiry.
The runtime send failure retains native reason 10 after removal of the
native incomplete-body reason. Boundless reports this number to the caller.

Boundless's `independent_oscore_inner_admission_order_and_echo_disposition`
covers authenticated malformed ACK, absent initial IV, stale and
malformed terminal responses, native receive-state expiry, the Block1
answer after a native expiry sweep, and retry send refusal.
The test-only expiry hook runs the real native sweeps.
Boundless's `independent_oscore_block1_echo_and_inner_option_format`
checks the peer's exact reassembled upload and nonce-bound retry answer,
and keeps a live Block2 body and observation usable after malformed options.
Boundless's `independent_oscore_echo_answers_when_the_retry_copy_cannot_fit`
exhausts the Command memory budget while Rust prepares the Echo retry.
It verifies delivery of the peer's 4.01 without a retry on the wire.

## Application-owned blocks over supplied message I/O

The supplied client keeps only the native message
exchange. It uses a non-pumping capacity snapshot and ends setup on
missing CSM at the I/O timer. CSM options accumulate in
either order, including the peer maximum before the blockwise bit. The
owner can use native optional Request-Tag insertion, preserving the two
pinned insertion sites and the wrapping, minimal-width counter.

The ordinary client dispatches valid messages to the application after
its message and OSCORE association effects. In the supplied client a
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

## Report the peer CSM deadline (Boundless #3274)

Upstream clears the timer wait. Our supplied reliable client already
attempts Abort and disconnects on expiry. Report expiry between those
steps so the opening caller can distinguish it from a transport loss.
Boundless sets a finite 20000 ms wait before polling. The ordinary setter
clamps at 10000 ms. Keep ordinary contexts unchanged. On earlier caller
retirement attempt Abort only if still waiting for CSM. Upstream release
does not send it. Native expiry already disconnects and leaves that state.
The binding checks one Abort on either path and none after readiness.
Retire when upstream supports this wait and missing-CSM handling.

## Elective response options (Boundless #3296)

Adapt upstream fe0097c59d675fb3d0d0d90761fc6fec68425ee2 and
28cb409c4aedaa8a1e0116b2e64b616f7f85f453 to 4.3.5b. Retire the
backports on a release containing both. Keep the occurrence evidence
hook until upstream provides it. Classify both during the checked option
walk before OSCORE reconstruction, so a bad length precedes repetition
and occurrence counts include rejected values. Only response ETags are
singletons. Requests keep their existing rules. Signaling uses its own
option registry. Preserve critical and malformed packet refusal.

The binding counts ignored and retained options together. Keep the first
overflow marker beyond the Server's 128 options to bound allocation before
admission. A failed allocation refuses the PDU. Authenticated inner evidence
moves to the reconstructed PDU, never from the untrusted outer envelope.
The binding's elective, signaling and receive-limit regressions and the
Server's protected peer exercise these paths.

RFC 9175 §2 requires 1–40 bytes. Both v4.3.5b and upstream develop
check only the upper bound. An empty response Echo can displace the
usable singleton and prevent challenge handling or subsequent reuse.
No matching upstream fix found. Reject that length before selecting the
singleton, leaving request handling unchanged. Recheck at the next update
and retire when upstream enforces the lower bound. The binding exercises
both orders and an empty value alone.

## One initial DTLS certificate refusal (Boundless #1037)

Upstream v4.3.5b sends OpenSSL BIO writes through the session and marks
a refused write retryable. Supplied I/O may already have stopped because
the verifier selected the opening failure. Only an opt-in leaf rejection
can offer a standalone initial DTLS 1.2 bad_certificate record directly
to its original owner. Consume even on mismatch, invalidate on nested
reads, return or release, and do not request retries on that failed
handshake. Preserve the verifier refusal and normal upstream timeout,
shutdown and free paths. No alert construction, new poll or delivery
assurance. Other sessions keep the original BIO path.

CUnit t_runtime_initial_alert checks the record fields, mixed and short
writes and single consumption. The boundless CoAP direct and SOCKS tests
exercise the selected failure and actual OpenSSL datagram through
libcoap-rs controlled I/O. Retire with this supplied transport requirement.
