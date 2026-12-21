# Dropbox 插件

- 源码：`plugins/drives/cloud_storage/src/cloud_storage_plugin.cpp`
- 认证：通过 `get_current_account` 校验 Dropbox OAuth token
- 账号数据：账号信息、已用空间和分配空间
- 下载：公共分享链接使用 Dropbox 下载模式
- 待完成：私有下载所需请求头、目录浏览、上传会话、暂停/取消/恢复、文件操作、分享，以及 mock 和真实服务验收
