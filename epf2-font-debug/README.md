# EPF2 Font Debug Upload

请将原始字体文件上传到本目录：

- 文件名：`NotoSerifCJK_16.vlw`
- 必须是 M5Stack / TFT_eSPI VLW Font Creator 导出的原始 VLW 文件
- 请不要压缩、改名或重新保存文件

上传后请在聊天中告诉我“已上传”。我会读取原始字节，核对 VLW header、14 条 glyph 记录、bitmap 数据偏移、每个字形的 Alpha 数据长度及文件尾部，再决定转换器的修复方式。

注意：本目录仅用于本次字体格式诊断。不要上传密码、令牌或其他私人文件。


## 四栏字形标注器（13px / 16px 文泉驿 BDF 参考）

打开 `EPF2_GB2312_Batch_Annotator.html`，依次载入：
1. 原始 `NotoSerifCJKtc-Regular.otf`；
2. 转换器生成的实际 `.epf`（用于显示真实 EPF2 输出）；
3. 文泉驿 BDF 参考 JSON。可选 13px 或 16px，下载方式见下方。

第四栏现在同时接受两种原始 BDF 数据：
- **13px**：`wenquanyi_13px.bdf`，6763 个 GB2312 字形。
- **16px**：`wenquanyi_12pt.bdf`，本轮新提取，6763 个 GB2312 字形。字体全局 FONTBOUNDINGBOX 为 16×19；本次抽查的「测、中、国、文、贝、人、读、横」均为 16×16 字形，BBX 偏移为 (0,-2)。

两种 JSON 都可在标注器同一个「文泉驿 BDF 参考 JSON」输入框中载入，第四栏标题会自动标明 13px 或 16px。当前四栏分别为 OTF 原字、FreeType 灰度、EPF2 实际输出、文泉驿 BDF 参考。不同字体的字面尺寸和 BBX 不同，比较时不得擅自平移或缩放点阵坐标。

下载最新成功运行的 [16px BDF artifact](https://github.com/lkp03630-lang/1.5/actions/runs/49562189311)，artifact 名称为 `wqy-bdf-gb2312-16px-reference`；解压后选择 `u8g2_wqy_gb2312_16px.json`。同一运行也会提供 `u8g2-wqy-gb2312-13px-reference`。

## 16px U8g2 压缩 C 数组解码（仍为实验状态）

上传压缩包中的 `u8g2_font_wqy16_t_gb2312` C 数组长度为 318090 字节。新增 GCC 对照步骤，已验证 Python 提取的 318090 字节与 GCC 编译 C 数组后导出的字节完全一致，排除了 C 字符串解析器改变原始数据的可能。

但压缩数组全量解码仍被记录链中的 `U+C981`、size=0 阻断。记录前一条从偏移 51076、长度 165，恰好结束于 51241；51241 处原始字节为 `c98100...`。因此不能擅自跳过，也不能将压缩解码器标记为完成。抽查中，部分压缩字形使用紧缩 BBX（例如「中」为 11×16），而 BDF 是 16×16 字格；必须先按字形偏移还原到同一坐标系，才可逐点比较。当前可供实际标注的 16px 参考采用原始 12pt BDF，不依赖这个未通过验证的压缩解码器。 本轮已把紧缩 BBX 按 x/y 偏移还原到 16×16 BDF 坐标，压缩字库的「中、国、文、人」四字与原始 BDF 点阵逐点完全一致；「测、贝、读、横」仍会在扫描链中遇到该零长度记录，暂不能完成压缩字库对照。

最近一次工作流：
https://github.com/lkp03630-lang/1.5/actions/runs/49561858749

本轮 16px BDF 结果：6763/6763 字形，缺失 0；JSON 约 2.4 MB。13px BDF 仍为 6763/6763。
