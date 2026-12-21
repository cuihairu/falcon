# Dropbox Plugin

- Source: `plugins/drives/cloud_storage/src/cloud_storage_plugin.cpp`
- Authentication: Dropbox OAuth token validation through `get_current_account`
- Account data: account identity, used space and allocated space
- Download: public shared links use Dropbox download mode
- Remaining work: API request headers for private downloads, directory browsing, upload sessions, pause/cancel/resume, file operations, sharing, mock and real service acceptance
