# Google Drive Plugin

- Source: `plugins/drives/cloud_storage/src/cloud_storage_plugin.cpp`
- Authentication: Google Drive Bearer token validation through `drive/v3/about`
- Account data: display name, email, storage usage and limit
- Download: public share URL and authenticated `files/{id}?alt=media` URL generation
- Remaining work: directory browsing, resumable upload, pause/cancel/resume, delete, move, copy and share operations; mock and real service acceptance
