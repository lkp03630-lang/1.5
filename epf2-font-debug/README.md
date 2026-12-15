# EPF2 Font Debug Upload

请将原始字体文件上传到本目录：

- 文件名：`NotoSerifCJK_16.vlw`
- 必须是 M5Stack / TFT_eSPI VLW Font Creator 导出的原始 VLW 文件
- 请不要压缩、改名或重新保存文件

上传后请在聊天中告诉我“已上传”。我会读取原始字节，核对 VLW header、14 条 glyph 记录、bitmap 数据偏移、每个字形的 Alpha 数据长度及文件尾部，再决定转换器的修复方式。

注意：本目录仅用于本次字体格式诊断。不要上传密码、令牌或其他私人文件。


## 四栏字形标注器（新增 U8g2 文泉驿参考）

打开 `EPF2_GB2312_Batch_Annotator.html`，依次载入：
1. 原始 `NotoSerifCJKtc-Regular.otf`；
2. 转换器生成的实际 `.epf`（用于显示真实 EPF2 输出）；
3. 从 [U8g2 参考提取工作流](https://github.com/lkp03630-lang/1.5/actions/workflows/inspect-u8g2-reference.yml) 最新成功运行下载的 `u8g2-wqy-gb2312-13px-reference` artifact ZIP，解压后选择其中的 `u8g2_wqy_gb2312_13px.json`。

第四栏是从上传的 `u8g2_wqy-master.zip` 内 `wenquanyi_13px.bdf` 原始 BDF 解出的 6763 个 GB2312 点阵，不是把它伪称为 U8g2 16px 压缩字库。当前四栏分别为 OTF 原字、FreeType 灰度、EPF2 实际输出、文泉驿 BDF 13px 参考。不同字体的字面尺寸和 BBX 不同，比较时不得擅自平移或缩放点阵坐标。

本次提取工作流已验证：GB2312 请求 6763 字，成功解析 6763 字，缺失 0 字。
