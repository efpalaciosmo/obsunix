# Instructions for OBSUnix feature agents

Apply this handbook when a task expressly asks you to implement or integrate an OBSUnix work packet. The assigned packet defines your scope. Read the [product specification](product-spec.md), [contracts](contracts.md), and [integration plan](integration.md) before changing code. The [research notes](../NATIVE-ARCHITECTURE.md) explain the rationale and current platform evidence.

## Start a task

- Confirm the packet ID, owner, dependencies, and allowed paths from the [work packet index](work-packets.md). Inspect the checkout and existing changes before editing.
- Use an isolated branch or worktree when available. Start from the shared P0 revision agreed by the integration owner. Preserve existing work and coordinate before touching another packet's paths.
- Establish how the feature can be exercised with synthetic inputs or fake adapters. Use the normal product entry point or public component interface when it exists.
- When a dependency is missing, keep moving on owned code and fixtures where possible. For a shared interface change, send the proposed change and affected consumers to the contract owner. The contract owner coordinates that change before dependent branches adopt it.

## During implementation

- Keep the public core interface usable without a running compositor, capture session, or desktop toolkit. Infrastructure types belong inside the adapters that use them.
- Keep media callbacks short and UI updates asynchronous. Preserve source identity, session identity, and timestamps across the affected lifecycle.
- Handle success, denied permission, cancellation, device loss, and repeated cleanup where they apply to the packet. Describe environmental checks with the conditions needed to reproduce them.
- Keep package and dependency changes within the assigned component. The integration owner coordinates changes to root build files, shared contracts, app bootstrap, and end-to-end fixtures.
- Use the scoped fixture or existing tests that demonstrate acceptance. If a host-only test needs a portal picker, device, GPU driver, or live endpoint, record that prerequisite and what was verified without it. Keep real stream keys and personal captures out of logs, test data, and commits.

## Handoff

Include these items in your handoff or review description.

- Packet ID, branch or changeset, and the contract revision used.
- User-visible behavior delivered and the component entry point used.
- Files or paths changed, build or test commands run, and their results.
- Fixture inputs and expected outputs that the integration owner can reuse.
- External prerequisites, environment-dependent checks still pending, and any contract decisions or limitations.
- The next integration dependency, if one remains.

A packet is ready for integration when its owned behavior is demonstrated and its outstanding integration checks are identified. A full feature is ready for release after its cross-component and relevant desktop or Flatpak checks pass.
