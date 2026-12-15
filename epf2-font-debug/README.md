# WQY 原生点阵 EPF2（16px）

本目录现以 **U8g2 的 `u8g2_font_wqy16_t_gb2312` 原生点阵**为唯一正式字形来源，不再维护 NotoSerif 的灰度阈值转换与逐字修补实验。

## 正式字库

- 字符集：GB2312 一级、二级汉字，共 6763 字。
- 字形源：U8g2 WQY 16px 压缩点阵。
- 字形验证：每个压缩字形均已与原始 16px WQY BDF 的 BBX 对齐点阵逐点比对；缺失 0、歧义 0。
- EPF2：v1，32 字节文件头、24 字节索引项、逐行对齐 MSB-first 1bpp 位图。
- 每个字形保留原始宽、高、x 偏移、基线 y 偏移和 advance；不做缩放、不做灰度阈值、不自动增删点。
- EPF2 的 `by` 使用 bitmap_top，因此由 U8g2 的 baseline-relative `y` 转为 `by=-y`。

## 当前正式构建

GitHub Actions 已成功构建并校验正式字库：

- [WQY 原生 EPF2 构建记录与产物](https://github.com/lkp03630-lang/1.5/actions/runs/49589706155)
- Artifact：`U8G2-WQY-GB2312-16px-EPF2`
- 输出：6763 字，375190 bytes
- SHA-256：`4e544b59f03f41e91085869a08d7e53c0f8e8932fea9010e9b39ce44d558b409`

Actions artifact 当前保留 90 天。完整交付包另含已验证 JSON、转换器和校验报告，可离线重复生成。

## 本地转换

需要 Python 3。将经过完整 BDF 校验的文件 `u8g2_wqy_gb2312_16px_verified.json` 与脚本放在一起，执行：

```bash
python tools/build_wqy_epf2.py u8g2_wqy_gb2312_16px_verified.json U8G2_WQY_GB2312_16px.epf
```

脚本会拒绝缺字、重复码点、几何错误、索引错误和位图打包不一致，并输出同名 `.epf.json` 校验报告。

## 重要说明

EPF2 文件结构沿用原转换器 v15.3 的 EPF2 v1 定义。此仓库目前没有 ESP32 阅读器固件源码，因此本次完成的是字库格式级生成与逐字节校验；不能把它描述成已在设备上完成读取测试。接入固件时，读取端需按 EPF2 v1 的 32/24 字节布局解析，并将 `bx/by/advance` 用于基线排版。

## 原始来源

`u8g2_wqy-master.zip` 保留为可追溯的原始 U8g2 WQY 字形源。不要用旧 NotoSerif 标注坐标覆盖 WQY 点阵。
