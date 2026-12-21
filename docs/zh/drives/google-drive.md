# Google Drive 插件

- 源码：`plugins/drives/cloud_storage/src/cloud_storage_plugin.cpp`
- 认证：通过 `drive/v3/about` 校验 Google Drive Bearer token
- 账号数据：显示名、邮箱、已用空间和总空间
- 下载：支持公共分享地址和授权 `files/{id}?alt=media` 地址生成
- 待完成：目录浏览、可恢复上传、暂停/取消/恢复、删除、移动、复制、分享，以及 mock 和真实服务验收
