# Cardputer Zero client protocol

## Network endpoints

All authenticated Okou chat operations use `POST https://api.okou.ai/mcp`. This
is the only production endpoint that receives an Okou bearer authorization header.
Voice uploads use the same MCP endpoint and `okou:chat:send` scope.
Snapshot downloads use signed GET URLs supplied by MCP. They carry no Okou
access token and do not follow redirects.

Device sign-in, token renewal and revocation use the [OAuth endpoints](auth-setup.md).
Realtime delivery uses Ably. The standalone package checks GitHub for
[signed updates](updates.md). The Store edition receives updates through the launcher.

## Fixed conversation

The first launch for an account and workspace reserves a UUID in private storage, then
calls the MCP tool `create_chat_thread` with that `clientThreadId` with the title `Cardputer Zero`.
A retry reuses that reservation. Later launches check the saved thread with `get_chat_messages`.
Only the tool's explicit not-found result permits replacing an established thread.
The binding includes the API origin, user and organization.

## History and reader

The first `get_chat_messages` call returns a snapshot pointer and the first page
of event rows together. The client reads a signed NDJSON archive without OAuth
or client headers, then applies the inline rows. While more pages are available it
continues with the matching sequence and event ID. It validates thread identity,
strict ordering and the returned cursor before committing its in-memory history.
After an Ably notification or reattach, it resumes from that cursor. An expired
cursor permits one rebuild. Limits are 8,192 events per reconstruction, 200 recent rows for
presentation and 32 KiB of text per message.

Assistant `output.message.payload.content` is Markdown, including literal code and
JSON. The reader formats `createdAt` in the device's local time zone when available.
Approval links and unsupported actions direct the reader to Okou Web. Input
metadata and tool events are omitted from the reader.

An input carrying `revokesEventId` replaces the referenced row and retains the
original input identity for acknowledgement. Independent sends of the
same clip remain distinct. Run completion, cancellation and failure apply only to
rows with the matching run ID.

## Voice messages

Hold Enter to push-to-talk (release to send), or double-tap Enter to lock
hands-free recording (tap Enter again to send), capturing 16 kHz mono PCM16
through the configured ALSA device (default `pulse`) for up to ten minutes. A
single short Enter tap is ignored. Press Esc to discard. Recordings shorter than
one second are skipped without uploading. The waveform uses the captured sample
peaks.

1. Encode mono 20 ms Opus packets at 32 kbit/s. While recording, call
   `upload_voice_chunk` with a fresh `recordingId` for the clip, `offset` starting
   at zero, 250 base64 `packets` and the encoder delay in 48 kHz units (`preSkip`).
   The engine sends one batch at a time. Capture continues during network I/O.
2. Advance only to the acknowledged packet offset. On Send, flush the encoder
   and include the unpadded 16 kHz sample count (`samples`) with the last batch.
   Validate the returned offset and `fileId` before submitting the message.
3. Call `send_chat_message` with the fixed thread ID, a durable `clientEventId`
   and a version-1 `userMessage`. Its voice part carries the clip file ID and its
   additional-info part describes the handheld reader.

A failed batch stays in memory. Send drains the queue, and Ctrl+R retries a
failed submission with the same unacknowledged batch or a completed file ID.
Esc stops capture and sends `discard: true` with an empty packet list for an
unfinished upload. Abandoned batches expire after one hour of inactivity.

Before submission the client persists the event ID in the existing private
account- and thread-scoped ledger. A matching successful response clears the reservation. Definite
4xx rejections also clear it, except 408 and 409. An ambiguous response keeps the
reservation across restarts. A complete, validated history read releases it after
finding the matching input ID or its promotion.

## Realtime

The client exchanges the signed TokenRequest from `get_chat_realtime_token` with
Ably. Its WebSocket uses protocol v6 and attaches in subscribe mode to
`user-org:<user>:<org>`. Attaching, losing channel continuity, or receiving
`chatThreadMessageCreated:<id>` or `chatThreadDetailChanged:<id>` for the fixed
thread schedules a history refresh. The callback carries no message content.

The worker renews credentials before expiry or on an AUTH challenge, and reconnects
after transient failures with bounded exponential backoff. A reconnect supplies
the connection key and channel serial when available and catches up after attach.
