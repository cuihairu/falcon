# Cloud Drive Plugins

Falcon keeps each cloud drive integration in its own plugin document. The plugin is loaded through the stable C ABI in `plugins/drives/cloud_storage`; provider specific credentials and API behavior stay inside the provider adapter.

## Provider documents

- [Google Drive](./google-drive)
- [OneDrive and SharePoint](./onedrive)
- [Dropbox](./dropbox)
- [Yandex Disk](./yandex-disk)
- [MEGA](./mega)
- [pCloud](./pcloud)
- [Nextcloud](./nextcloud)

## Shared rules

Every provider document records authentication, account and quota APIs, directory and file operations, download and upload behavior, pause and resume support, sharing, test coverage, and release status. A public share link parser is recorded separately from a completed native provider implementation.

The implementation target is tracked by `CLOUD-PLUGIN-ALL-001` in the repository root `todo.md`.
## Domestic providers

- [Baidu Netdisk](./baidu-netdisk)
- [Lanzou Cloud](./lanzou-cloud)
- [Aliyun Drive](./aliyun-drive)
- [Tencent Weiyun](./tencent-weiyun)
- [115 Cloud](./cloud-115)
- [Quark Drive](./quark-drive)
- [Tianyi Cloud](./tianyi-cloud)
- [PikPak](./pikpak)
