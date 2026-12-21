# OneDrive 与 SharePoint 插件

- 源码：`plugins/drives/cloud_storage/src/cloud_storage_plugin.cpp`
- 认证：通过 Microsoft Graph `/me` 校验 Bearer token
- 账号数据：用户信息和网盘配额
- 下载：支持公共分享 token 接口和授权 `drive/items/{id}/content`
- 待完成：SharePoint 网盘选择、目录浏览、可恢复上传、暂停/取消/恢复、文件操作、分享，以及 mock 和真实服务验收
