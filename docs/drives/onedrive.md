# OneDrive and SharePoint Plugin

- Source: `plugins/drives/cloud_storage/src/cloud_storage_plugin.cpp`
- Authentication: Microsoft Graph Bearer token validation through `/me`
- Account data: user identity and drive quota
- Download: public share token endpoint and authenticated `drive/items/{id}/content`
- Remaining work: SharePoint drive selection, directory browsing, resumable upload, pause/cancel/resume, file operations, sharing, mock and real service acceptance
