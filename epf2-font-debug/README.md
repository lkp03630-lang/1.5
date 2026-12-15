# EPF2 Font Debug Upload

请将原始字体文件上传到本目录：

- 文件名：`NotoSerifCJK_16.vlw`
- 必须是 M5Stack / TFT_eSPI VLW Font Creator 导出的原始 VLW 文件
- 请不要压缩、改名或重新保存文件

上传后请在聊天中告诉我“已上传”。我会读取原始字节，核对 VLW header、14 条 glyph 记录、bitmap 数据偏移、每个字形的 Alpha 数据长度及文件尾部，再决定转换器的修复方式。

注意：本目录仅用于本次字体格式诊断。不要上传密码、令牌或其他私人文件。


## 四栏字形标注器（13px / 16px 文泉驿参考）

打开 `EPF2_GB2312_Batch_Annotator.html`，依次载入：
1. 原始 `NotoSerifCJKtc-Regular.otf`；
2. 转换器生成的实际 `.epf`（用于显示真实 EPF2 输出）；
3. 文泉驿参考 JSON。可选 13px BDF、16px BDF，或本轮生成的 16px U8g2 压缩验证版。

第四栏支持三种参考：
- **13px BDF**：6763 个 GB2312 字形。
- **16px BDF**：来自 `wenquanyi_12pt.bdf`，6763 个 GB2312 字形。
- **16px U8g2 压缩验证版**：从 `u8g2_font_wqy16_t_gb2312` 原始 C 数组恢复，6763 个字形；每个字形都通过原始 BDF 的 BBX 坐标还原后逐点完全匹配。

三种 JSON 都可在标注器同一个「文泉驿参考 JSON（13px/16px，BDF或U8g2压缩）」输入框中载入。第四栏会自动标明参考类型。当前四栏分别为 OTF 原字、FreeType 灰度、EPF2 实际输出、文泉驿参考点阵。不同字体的字面尺寸和 BBX 不同，比较时不得擅自平移或缩放原始点阵坐标。

[下载最新运行的 16px U8g2 压缩验证版 artifact](https://github.com/lkp03630-lang/1.5/actions/runs/49563268479)，artifact 名称为 `u8g2-wqy-gb2312-16px-verified-compressed`。解压后选择 `u8g2_wqy_gb2312_16px_verified.json`。
同一运行也提供 `wqy-bdf-gb2312-16px-reference` 和 `u8g2-wqy-gb2312-13px-reference` 两个 BDF 参考 artifact。

## 16px U8g2 压缩字库恢复与验证

原始 C 数组长度为 318090 字节。Python 提取字节已与 GCC 编译该 C 数组后导出的结果逐字节一致。普通 U8g2 索引链解码在偏移 51241 遇到 `U+C981`、size=0 的异常记录；没有跳过或修改该记录。

为恢复后续字形，新增 `tools/recover_wqy_u8g2_16px_by_bdf.py`：
1. 保留正常索引解码的第一块 2553 个字形；
2. 对其余 4210 个字形，在原始数组中检索候选记录头；
3. 每个候选都必须通过长度检查、压缩位流解码和 BBX 尺寸检查；
4. 将紧缩 BBX 按 x/y 偏移还原到原始 BDF 的 16×16 坐标；
5. 只有与原始 BDF 点阵逐点完全一致、且仅有一个匹配位置的候选才会被接受；零匹配或多匹配均不写入结果。

本轮实际验证结果：
- 第一块正常索引解码：2553/2553，逐点完全一致。
- 后续候选恢复：4210/4210，全部唯一匹配。
- 总计：6763/6763，缺失 0，歧义 0。
- 输出文件：`u8g2_wqy_gb2312_16px_verified.json`，约 2.45 MB。

这意味着 16px U8g2 压缩参考已恢复完整并通过独立 BDF 点阵校验。原始异常记录仍保留在源数据中；恢复程序没有通过篡改记录长度或盲目跳过来伪造连续索引链。

最新验证工作流：
https://github.com/lkp03630-lang/1.5/actions/runs/49563268479
