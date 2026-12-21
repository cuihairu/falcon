# 云盘插件

Falcon 为每种网盘单独维护插件文档。运行时插件统一通过 `plugins/drives/cloud_storage` 的稳定 C ABI 加载，厂商凭据和 API 行为封装在对应适配器中。

## 厂商文档

- [Google Drive](./google-drive)
- [OneDrive 与 SharePoint](./onedrive)
- [Dropbox](./dropbox)
- [Yandex Disk](./yandex-disk)
- [MEGA](./mega)
- [pCloud](./pcloud)
- [Nextcloud](./nextcloud)

## 统一规则

每个厂商文档都记录认证、账号与配额 API、目录和文件操作、下载与上传、暂停和恢复、分享、测试覆盖和发布状态。公共分享链接识别与完整的原生网盘能力分别记录。

实现目标由仓库根目录 `todo.md` 中的 `CLOUD-PLUGIN-ALL-001` 跟踪。
## 国内网盘

- [百度网盘](./baidu-netdisk)
- [蓝奏云](./lanzou-cloud)
- [阿里云盘](./aliyun-drive)
- [腾讯微云](./tencent-weiyun)
- [115 网盘](./cloud-115)
- [夸克网盘](./quark-drive)
- [天翼云盘](./tianyi-cloud)
- [PikPak](./pikpak)
