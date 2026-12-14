# NotoSerifCJKtc 16px GB2312 VLW 生成器

## 文件准备

1. 使用 Processing 4 打开本目录中的 `Create_NotoSerifCJKtc_16_GB2312.pde`。
2. 在 sketch 的 `data` 子目录中放入字体文件，文件名必须是：
   `NotoSerifCJKtc-Regular.otf`
3. 运行 sketch。

## 输出

运行成功后，在 sketch 文件夹中生成：

- `NotoSerifCJKtc_16_GB2312.vlw`
- `font_build_report.txt`

字符集由程序自动构造，不需要手工复制 Unicode 编码：

- GB2312：7445 个有效字符，其中 6763 个汉字、682 个符号
- ASCII 可打印字符：95 个（空格至波浪号）
- 去重后请求字符总数：7540

字号为 16px，使用 Processing 的平滑字体栅格化。输出文件名与旧的
`NotoSerifCJK_16.vlw` 不同，不会覆盖旧文件。

## 重要说明

- 请确保 OTF 文件确实是你目前使用的 `NotoSerifCJKtc-Regular.otf`，并放在 sketch 的 `data` 文件夹。
- 字符集包含 GB2312 标准字符，不等于字体文件一定含有每一个字形。程序会通过 Processing 的 PFont 字形查询统计缺字，并写入报告。
- 本生成器目前只负责导出完整字符集 VLW；尚未在你的电脑和 Processing 环境中实际运行，生成后请把 VLW 与报告上传回仓库供后续逐字核验。
