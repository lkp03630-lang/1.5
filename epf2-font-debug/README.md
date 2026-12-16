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

## SD 卡安装

将构建产物 `U8G2_WQY_GB2312_16px.epf` 复制到 SD 卡的 `/fonts/` 目录，文件名必须保持一致；固件也会尝试从 SD 卡根目录读取同名文件作为备用路径。示例：

```text
SD卡/
├── fonts/
│   └── U8G2_WQY_GB2312_16px.epf
└── books/
```

字库文件约 375 KB，不需要烧录进 ESP32-C3 Flash；SD 卡未装字库或加载失败时，程序会退回固件内 U8g2 字体。

## 重要说明

EPF2 文件结构沿用原转换器 v15.3 的 EPF2 v1 定义。ESP32-C3 读取端已接入阅读正文、屏幕设置、书架标题、章节标题及主要提示等 16px 主文字，并统一使用 EPF2 字形 advance 测量宽度；14px/12px 紧凑界面文字仍使用固件内 U8g2 字体，避免把 16px 字形错误缩放冒充小字号。读取端按 EPF2 v1 的 32/24 字节布局解析，并将 `bx/by/advance` 用于基线排版。最新固件改动仍需完成对应 CI 编译和设备实屏验证。

## 原始来源

`u8g2_wqy-master.zip` 保留为可追溯的原始 U8g2 WQY 字形源。不要用旧 NotoSerif 标注坐标覆盖 WQY 点阵。


## 屏幕型号说明

**必须区分驱动 API 类别与实物面板颜色。** GxEPD2 上游将 `GxEPD2_290_T94` / `GxEPD2_290_T94_V2` 实现归在 BW 驱动类别（`hasColor=false`），但本项目记录的用户实物反馈是：汉塑 2.9 三色屏可由 T94 驱动正常显示，刷新必须全刷；T94_V2 也有用户报告可用，现已接入独立固件后端，可从设备菜单单独选择。这里的 `BW` 指驱动 API/绘制类别，不代表实物屏必然是黑白屏。汉塑三色屏分别登记 T94 与 T94_V2 两组精确驱动关系，二者均由独立固件后端构造，并按三色面板能力锁定全刷；不得把这个限制传播到黑白屏。威锋 2.9 英寸黑白屏 + T5/T5D 的局刷能力继续保留。设置菜单按适配的面板尺寸/类型与驱动型号列出，不按品牌分类；型号列表在屏幕内框中滚动显示，长名称按实际字体宽度截断，不会绘制到边框外。

参考：  
- https://github.com/ZinggJM/GxEPD2/blob/master/src/epd/GxEPD2_290_T94.h  
- https://github.com/ZinggJM/GxEPD2/blob/master/src/epd/GxEPD2_290_T94_V2.h


## ESP32-C3 固件分区要求

当前多尺寸 BW 驱动固件在 Arduino-ESP32 3.3.12 + GxEPD2 1.6.9 下，使用默认 `Default 4MB with spiffs` 分区时程序区只有 1,310,720 bytes，无法容纳全部已接入后端。4MB Flash 的 ESP32-C3 开发板请在 Arduino IDE 的 **Tools → Partition Scheme** 选择 **Huge APP (3MB No OTA/1MB SPIFFS)**，再编译/烧录。此方案提供 3,145,728 bytes APP 空间，但不支持 OTA 双分区升级；固件更新需通过 USB/串口烧录。阅读器书籍与 EPF2 字库仍存放 SD 卡，不依赖 SPIFFS。若开发板 Flash 不是 4MB，必须先核实实际容量，不能直接套用此分区方案。


### 屏幕设置操作
- 设置页分为“屏幕型号”和“刷新模式”两项，短按 MODE 在两项间切换，UP/DOWN 选择。
- 型号列表采用屏内弹窗式滚动列表，不再把所有型号横向铺开；长型号根据当前 EPF2 字体宽度截断。
- MODE 长按打开保存确认框，UP/DOWN 在“取消”和“保存并重启”间切换，短按 MODE 确认。取消不写入配置；保存后显示断电更换屏幕提示，断开 USB/外部供电后更换屏幕，再手动重新上电。
- 刷新模式仅在当前面板/驱动组合明确支持局刷时开放“优先局刷”；三色屏或能力未确认的组合保持全刷，不套用黑白屏局刷规则。
