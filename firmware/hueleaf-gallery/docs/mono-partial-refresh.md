# 黑白局部内容更新（v2）

## 能力与边界

黑白 UI 使用现有 FrameFilm MonoFast 波形，保存当前/上一帧两个 43,200 字节平面。
`screen_driver_show_mono_bitmap()` 在有效前帧上逐像素比较，计算精确的逻辑脏矩形。
名称选择器和提示页已通过该入口使用差分更新，不需要改 BLE 协议。

图库中的完整 `.bin` 图片也会在读取内容指纹时检查像素编码：只有整张图片严格使用黑/白（0/1）
且 MonoFast 开启时，才解码到现有 UI 画布并走差分路径。状态条在解码后合成；含任一彩色像素
（即使该像素会被状态条覆盖）都继续走六色 OTP。无需改变上传格式或客户端，可以上传一组
仅局部内容不同的黑白图片后切换显示；传输到设备的仍是完整图片。

- 没有变化：直接成功返回，不写 SPI、不发 DRF、不改变显示 generation，也不推进周期清理计数。
- 有变化且前帧有效：沿用 MonoFast old/new 编码更新，日志打印内容的脏矩形。
- 首次、深睡/复位后、彩图覆盖、缓冲所有权变化或失败后：不复用旧基线，先完整清理再重建。
- 默认每 20 次有变化的稳态更新执行 `mono_clear`；初始完整清理和周期清理可能整屏闪动。
- MonoFast 关闭或失败：把完整目标画布分块转换为六色 OTP 数据，执行完整刷新；只有物理回退成功才返回成功。

**本功能是内容差分，不是硬件矩形窗口。** 变化帧仍发送 172,800 字节完整面板 RAM，
不启用短写、不修改 LUT/电压/SPI 时钟；耗时不随矩形面积缩短。
脏矩形也不表示周期清理只作用于该区域。
彩色照片仍使用原六色路径；不支持在保留彩色背景的同时用 MonoFast 更新其中一块。

## 矩形更新 API

头文件为 `main/screen_driver/screen_driver.h`。

```c
esp_err_t screen_driver_update_mono_bitmap(uint8_t *canvas, size_t len,
                                           screen_mono_region_t region,
                                           const uint8_t *pixels, size_t pixels_len);
```

- `canvas`：调用者拥有、已经完整初始化的 480×720 黑白画布，长度必须为 `SCREEN_MONO_BYTES`。
  布局与 `screen_driver_show_mono_bitmap()` 相同：逻辑列优先，像素偏移为 `x * 720 + y`，MSB 优先，1 白、0 黑。
- `region`：逻辑坐标 `{x, y, width, height}`，原点在观看方向左上角。宽高必须大于零且完全在画布内；不静默裁剪。
- `pixels`：矩形自身的**行优先** 1bpp 数据，MSB 优先，1 白、0 黑。
  每行占 `(width + 7) / 8` 字节，行尾无效位忽略；`pixels_len` 必须等于行跨度乘高度。
- `pixels` 与 `canvas` 不可重叠。矩形外的画布像素保持不变，不增加完整帧缓存或动态分配。
- API 合成矩形后调用完整画布入口。调用者须串行化画布访问，显示期间不得改写画布或补丁。
  应使用应用原有的显示忙碌/运行状态保护，不能在 SPI/显示锁内重入此 API。
- 无效参数不修改画布、不操作屏幕。有效参数下若物理显示失败，画布保留目标内容供重试，
  不能把它当成已显示成功；前帧有效性由驱动维护。
- 传入画布必须保留区域外所需的**完整目标内容**。基线失效时驱动会用它重建整屏，不能只初始化矩形。

示例：已有完整白底黑白画布时，在 `(31, 93)` 放置一个 13×3 图案：

```c
/* canvas 已由应用分配并初始化；由应用串行化绘图和显示。 */
const uint8_t patch[] = {
    0x00, 0x07,  /* 13 个黑像素；最后 3 个 padding bit 被忽略 */
    0x7f, 0xf7,  /* 黑色边框、白色内部 */
    0x00, 0x07,
};
esp_err_t err = screen_driver_update_mono_bitmap(
    canvas, SCREEN_MONO_BYTES,
    (screen_mono_region_t){31, 93, 13, 3}, patch, sizeof(patch));
/* err != ESP_OK 时不要报告显示成功；可重试同一目标内容。 */
```

需要同时修改多个区域时，可以先用 `frame_rect()`、`frame_text()`、`frame_bits()` 等在完整画布中合成，
最后仅调用一次 `screen_driver_show_mono_bitmap()`。驱动会自动求全部变化的包围矩形，避免逐块刷新。

## 日志与验证

- `MonoFast rebuild region ...`：不能复用黑白基线，完整重建。
- `MonoFast differential region ... (full RAM transfer)`：逻辑脏矩形，仍整屏传输；清理次数以 timing 日志为准。
- `MonoFast unchanged: skip refresh`：没有变化，不执行物理刷新。

主机检查运行 `test_host/run.sh`：矩形行/列格式转换、非对齐边界、区域外保护、参数拒绝、
精确脏矩形、无变化跳过、周期清理，以及 SPI/刷新失败后的 OTP 回退与重试。
实际图库测试同时覆盖非对称黑白文件解码、任意彩色像素/禁用快刷后的 OTP 分流、状态条合成、
同名文件变化、错误长度和失败后重试。

## 离线比较

[局刷与彩色波形研究](refresh-lab.md) 提供可复现的选择器布局、前缀短写、残留 RAM、六色 OTP 与多阶段彩色波形对照，以及无需设备的测试色卡生成器。
