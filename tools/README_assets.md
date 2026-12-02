# 外部素材：打包、上传与拉取

## 1. 待上传内容

已整理到父目录：

```
E:\Works\2026\0604-Embed_EyeCare_ESP32S3_320x320\Software\external_assets\
├── bundle\                      ← 需要上传到外部存储的内容（约 109 MB，104 个文件）
│   ├── Public\SD_Source\        ← 视频、音频、字体、图片
│   ├── Public\UI\               ← UI 设计源文件与导出图
│   └── main\                    ← Sequence_3s.avi、testimage_0.rgb565
└── optional\                    ← 可选参考，不必上传
    ├── sample\                  ← 参考项目（113 MB）
    └── info_HTML\               ← 网页资料（2.3 MB）
```

**上传时请压缩 `bundle` 目录里的内容**，使压缩包内路径保持为：

```
Public/SD_Source/...
Public/UI/...
main/Sequence_3s.avi
main/testimage_0.rgb565
```

不要额外套一层 `bundle/`（脚本会自动兼容一层，但不推荐）。

推荐命令（在 `external_assets\bundle` 目录执行）：

```bash
# zip（视频本身已压缩，用 -0 存储模式更快）
zip -0 -r ../eyecare_assets_20261202.zip Public main

# 计算压缩包 SHA256
sha256sum ../eyecare_assets_20261202.zip
```

## 2. 上传后需要提供的信息

1. 下载链接
2. 压缩包 SHA256
3. 压缩格式（默认 zip；若是 7z 请先转成 zip 或 tar.gz）

拿到后会把这两项写入 `tools/assets.config.json`，无需改脚本。

## 3. 拉取与校验

在仓库根目录：

```bash
# 下载 + 校验压缩包 + 校验每个文件 + 安装到对应路径
python tools/fetch_assets.py

# 只校验本地文件（不下载）
python tools/fetch_assets.py --verify-only

# 临时用别的链接
python tools/fetch_assets.py --url "https://..." --sha256 "..." --force
```

脚本行为：
1. 下载压缩包并校验整体 SHA256（防止下载损坏或被替换）。
2. 解压后按 `tools/assets.sha256` 逐文件校验（104 项）。
3. 全部通过后才复制到 `Public/SD_Source/`、`Public/UI/`、`main/`。
4. 复制完成后再校验一次，确保落盘无损。
5. 任一步失败即退出，不会留下半成品。

## 4. 清单维护

`tools/assets.sha256` 由 `external_assets/bundle` 生成。素材变更后重新生成：

```bash
python -c "import hashlib,pathlib,sys; b=pathlib.Path(sys.argv[1]); print('\n'.join(f'{hashlib.sha256(p.read_bytes()).hexdigest()}  {p.relative_to(b).as_posix()}' for p in sorted(b.rglob('*')) if p.is_file()))" external_assets/bundle > tools/assets.sha256
```

## 5. 注意

- 这些素材已不在 git 历史中；新克隆的仓库必须跑一次拉取脚本才能构建完整 SD 卡内容。
- `main/canon.pcm` 仍保留在仓库里，因为 `main/CMakeLists.txt` 的 `EMBED_FILES` 直接引用它，体积仅 640 KB。
- `tools/gbk16_font.bin` 可用 `tools/generate_gbk16_font.ps1` 重新生成，不再入库。
