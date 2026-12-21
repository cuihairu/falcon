# Nextcloud Plugin

- Current state: native WebDAV storage preset is available in `libs/storage`; a full runtime drive plugin is not complete
- Required implementation: application password or OAuth flow, PROPFIND metadata, GET/PUT streaming, resumable transfer policy, MOVE/COPY/DELETE, public share management and isolated tests
- Compatibility: use WebDAV and OCS APIs instead of introducing a vendor-specific C++ SDK
