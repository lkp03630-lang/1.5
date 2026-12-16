# 编译验证矩阵

当前阅读器固件位于 `epf2-font-debug/duliyedu.ino`。源码已接入 14 种 BW API 后端：2.9 英寸 T5/T5D/T94；1.54 英寸 D67/T8/M09/M10；2.13 英寸 B74/B72/B73/BN；4.2 英寸 420/M01/GDEY042T81。2026-12-16 已通过 Arduino-ESP32 3.3.12 + GxEPD2 1.6.9 + ESP32-C3 `huge_app` 分区完整云端编译。编译通过不等于 14 种实物面板均已验证。

| 阶段 | 芯片 | 颜色后端 | 尺寸 | 预期检查 |
|---|---|---|---|---|
| 基线 | ESP32-C3 | BW | 2.9 | 现有T5/T5D/T94不回归 |
| BW扩展（已接入源码） | ESP32-C3 | BW | 1.54 D67/T8 / 2.13 B74/B72 / 2.9 T5/T5D/T94 / 4.2 420/M01 | 类头文件、模板实例、对象存储大小、GFX动态宽高 |
| 3C | ESP32-C3 | GxEPD2_3C | 1.54/2.13/2.9/4.2 | 色彩API、双平面缓存、全刷与局刷能力 |
| 4C | ESP32-C3 | GxEPD2_4C | 1.54/2.13/2.9/4.2 | 2bpp颜色编码、分页绘制、缓存峰值 |
| 配置 | ESP32-C3 | 全部 | 全部 | NVS版本迁移、CRC、未知ID回退 |
| 存储 | ESP32-C3 | 全部 | 全部 | 最大静态RAM、最小heap、SD读写期间刷新稳定性 |

## 每次构建必须记录

- Arduino-ESP32 core版本与GxEPD2标签（本数据库基准为1.6.9）。
- 编译使用的驱动类与颜色包装模板。
- Flash使用量、静态全局RAM、最大对象存储、运行时free heap与largest free block。
- 实际分页高度和缓冲区字节数。
- 是否因头文件包含导致无关驱动被编译或增加Flash。
- 编译日志和固件SHA-256。

## 重要工程限制

不同驱动类是不同C++模板类型。不能把它们直接作为同一个具体类型返回；应使用共同虚接口、placement-new对象存储或按构建配置只编译一个后端。黑白、三色、四色应分别适配，不能将 `GxEPD2_BW` 直接换成一个颜色类名就认为完成。


## 2026-12-16 后端接入状态

已在源码中增加 `GxEPD2_154_D67`、`GxEPD2_213_B74`、`GxEPD2_420` 三个 BW 后端，并将其纳入 placement-new 最大对象存储、驱动分派、绘图转发、分页刷新、旋转和 Adafruit_GFX 原生宽高设置。三条精确官方面板映射加入菜单；其局刷能力保持 Unknown，因此默认全刷。尚未在 ESP32-C3 / Arduino-ESP32 3.3.12 + GxEPD2 1.6.9 环境完成编译，也未接实屏验证。


## 第二批黑白后端（2026-12-16）

新增源码类型：`GxEPD2_154_T8`、`GxEPD2_213_B72`、`GxEPD2_420_M01`。对应面板分别为 GDEW0154T8、GDEH0213B72、GDEW042M01；独立模板实例、存储尺寸/对齐、析构、构造、初始化、旋转、分页和绘图转发均已加入源码。三者刷新能力均未知，运行策略全刷。当前状态仍为“源码接入、未完成 ESP32-C3 编译和实屏验证”。


## 2026-12-16 ESP32-C3 Flash 容量检查

GitHub Actions 已运行完整编译（Arduino-ESP32 3.3.12、GxEPD2 1.6.9）。编译器通过源码编译阶段，但默认 4MB 分区仅允许 1,310,720 bytes，生成固件 1,338,904 bytes（102%），最终因 `text section exceeds available space in board` 失败；静态全局 RAM 为 42,516 bytes（12%），不是本次失败原因。固件比默认 APP 分区超出 28,184 bytes。

工作流改用 ESP32-C3 官方 `huge_app` 分区（3MB 单 APP、无 OTA、约 1MB SPIFFS）重新验证。适用前提是开发板确有 4MB Flash；用户本地 Arduino IDE 也必须选择 **Huge APP (3MB No OTA/1MB SPIFFS)**。更改分区表会清除/重排 Flash 分区，首次切换建议完整烧录，不保留旧 SPIFFS 数据。该调整扩大程序区，不代表已优化固件体积；后续仍应关注 Flash 占用。


## 2026-12-16 完整 ESP32-C3 构建成功

GitHub Actions： [Build ESP32-C3 reader #49795595615](https://github.com/lkp03630-lang/1.5/actions/runs/49795595615)，结论 `success`。构建目标 `esp32:esp32:esp32c3:PartitionScheme=huge_app`，Arduino-ESP32 3.3.12、GxEPD2 1.6.9。

- Sketch：1,338,944 bytes，占 3,145,728-byte APP 分区的 42%。
- 全局变量：42,516 bytes，占 327,680-byte RAM 的 12%，剩余 285,164 bytes。
- 14 种 BW 后端均参与当前固件编译；T94_V2 仍未实现独立后端，不在菜单中。
- 构建有 5 处非致命 warning（2 处 volatile 计数递增、3 处未使用局部变量），随后已提交源码清理；警告清理后的版本需要再次 CI 编译确认。
- 本结果只证明云端编译与链接成功，不证明开发板烧录、启动、SD 读取、按键、刷新或任何具体面板实屏通过。

兼容关系解析测试：[E-paper compatibility resolver tests #49795610523](https://github.com/lkp03630-lang/1.5/actions/runs/49795610523)，结论 `success`。


## 2026-12-16 固件产物自动交付验证

GitHub Actions run [49798293387](https://github.com/lkp03630-lang/1.5/actions/runs/49798293387) 最终状态 `success`。在 ESP32-C3 `huge_app` 分区完整编译成功后，`actions/upload-artifact@v4` 成功上传二进制固件。

- Artifact：`ESP32-C3-Reader-Huge-APP`
- Artifact ID：`17000505264`
- Artifact 大小：1,797,178 bytes（ZIP 包）
- 下载入口：[Run 49798293387 / Artifacts](https://github.com/lkp03630-lang/1.5/actions/runs/49798293387)
- GitHub 默认保留至 2027-01-15（30天）。

该产物是可用于烧录测试的云端构建二进制；尚未在用户的 ESP32-C3 实物板上烧录或验证启动、SD 卡、按键及屏幕刷新。
