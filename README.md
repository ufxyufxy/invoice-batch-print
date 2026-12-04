# 电子发票批量排版打印

一款面向财务、行政和报销场景的 Windows 小工具：批量导入 PDF / OFD / 图片 / 数电票 XML 发票，按纸张和行列自动排版，然后打印、导出 PDF、导出 CSV 台账，并按票面字段批量重命名文件。

## 特点

- 单文件绿色版，Windows XP SP3 ~ Windows 11 可用，无需安装运行库。
- 支持 PDF、OFD、PNG/JPG 等图片、数电票 XML。
- Windows 10/11 可用系统 OCR 识别扫描件；Windows XP 不支持 OCR。
- PDF / OFD 按坐标还原票面文本，正确提取购买方、销售方、开票日期、发票号码、价税合计等字段。
- 数电票没有发票代码时自动留空，不会误取年份或统一社会信用代码。
- 列表显示、批量重命名、台账共用同一套字段；金额统一为含税金额（价税合计）。
- 列表支持“销售方 日期 号码”“销售方_日期_金额”等组合，销售方过长时列表只显示前 8 个字。
- 列表与预览之间的分隔条可拖动，调整列表宽度。
- 重复发票检测、历史重复提醒、一键去重。
- 编号、水印、页码、日期、页脚、裁切参考线、输出精度可调。
- 打印分带渲染，支持 300 / 600 / 900 / 1200 DPI。

## 下载

- Release 下载：https://github.com/ufxyufxy/invoice-batch-print/releases/latest
- 直接使用仓库内 `dist/电子发票批量排版打印.exe`，双击运行。

配置保存在 EXE 同目录的 `invoice-xp.ini`。

完整说明见 [使用说明.txt](使用说明.txt)。

## 目录结构

```
src/        纯 C + MuPDF 源码
dist/       编译好的单文件 EXE
使用说明.txt  完整使用手册
```

## 编译

需要 32 位 MinGW 与已编译的 MuPDF 静态库（源码中未附带第三方库）。大致命令：

```sh
windres src/app.rc -o build/app.res.o
gcc -std=c11 -O2 -D_WIN32_WINNT=0x0501 -DARCH_HAS_SSE=0 -municode -mwindows \
    -I<mupdf>/include -I<mupdf>/thirdparty/jbig2dec -I<mupdf>/thirdparty/zlib -Isrc \
    src/*.c build/app.res.o @objs.rsp \
    -static -static-libgcc -Wl,--gc-sections -s \
    -lgdi32 -lcomdlg32 -lcomctl32 -lshell32 -lshlwapi -luser32 -lkernel32 -ladvapi32 -lm \
    -o dist/电子发票批量排版打印.exe
```

## 联系方式

- 邮箱：ufxy@msn.com
- 项目地址：https://github.com/ufxyufxy/invoice-batch-print

免费使用，欢迎反馈问题和建议。
