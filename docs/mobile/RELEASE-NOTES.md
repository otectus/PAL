# PAL Mobile 2.1.0

Most of this needs PAL 2.1.0 on the desktop and a phone with full access. The app shows only what the paired desktop offers.

## New

- **Usage limits.** Conversations paused at a Claude Code or Codex usage limit show when PAL will continue them (marking estimated reset times when the provider gave no usable clock time), offer **Cancel auto-resume**, and expose **Automatically resume after provider usage limits** in owner desktop settings.
- **Provider inference, LiteLLM bridge, and xAI collections parity.** Advertises `provider.inference.v1` and `provider.bridge.v1` during owner capability negotiation, exposes the eligible **xAI document collections…** menu on Grok conversations, and gates every inference, OCR, bridge, and collections control independently against the desktop's negotiated operations.

## Changed

- **Faster composer editing and exact offline storage bounds.** Composer edits and scrolling reuse cached draft and immutable message weights instead of re-encoding retained history on every keystroke, while cache commits measure final serialized JSON, AES-GCM framing, and distinct referenced encrypted blobs accurately against the 20 MiB cap and refuse over-capacity additions with a clear notice without discarding protected drafts or pending commands.
- **Safer terminal control and paste.** Terminal input queues, sequence numbers, history reads, and asynchronous **Paste** operations are bound to the active lease and attachment generation, with lease re-validation before and after reading the clipboard.
- **Cleaner Android tooling and test suite.** Resolved all Kotlin deprecation and condition warnings across app and instrumentation builds, migrated terminal clipboard reads to `LocalClipboard`, switched the history action to `Icons.AutoMirrored.Filled.List`, replaced deprecated network inspection with a bounded `NetworkCallback` snapshot, and migrated Compose instrumentation tests to the v2 test rule API.

## Fixed

- **Offline send cleanup recovery.** Pending `sessions.send` commands persist non-sensitive cleanup evidence so accepted sends reconcile drafts and attachment blobs atomically after an app restart, deleting blobs only after durable metadata commit and prompting review for legacy records without evidence.
- **Older-message cursors, catalog batches, and search isolation.** Status refreshes preserve the oldest contiguous loaded history cursor; catalog hydration advances past missing session IDs and keeps legacy offsets across **Load more**; and overlapping session searches discard superseded successes and errors by search generation without erasing newer results.
- **Mid-dialog permission downgrades and stale accounts.** Provider Inference, LiteLLM Bridge, and xAI Collections dialogs dismiss cleanly on scope loss and invalidate stale account selections when a desktop account revision changes.
- **Terminal history isolation.** Switching or detaching terminals while a history read is in flight can no longer combine scrollback from one shell with the live screen of another.

## Compatibility

PAL Mobile needs Android 11 or later. It still works with older desktops and leaves out what they do not offer. An update signed with the same key keeps the pairing and the encrypted app data.
