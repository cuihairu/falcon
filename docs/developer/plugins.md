# Protocol development

A custom protocol can link only `Falcon::core`. Use `Falcon::download` for built-ins. Drive plugins have a separate ABI described in [architecture](./architecture).

1. Implement [ITransferProtocol](../api/plugins), including URL matching and metadata lookup.
2. Return a fresh `TransferSession` from `create_session` with the supplied task identity and generation.
3. In `run`, honor cancellation and the write barrier. Report progress and terminal events through the event emitter. Declare only the budgets supported by the backend.
4. Call `engine.register_protocol(std::make_unique<MyProtocol>())` before creating tasks. The bare engine has no built-in protocols.
5. Test successful completion, unknown protocols, missing sessions, pause, restart and stale events. See `libs/core/tests/unit/transfer_protocol_test.cpp` for an in-memory example.
