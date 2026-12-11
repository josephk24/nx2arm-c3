# DroidSpaces：DroidDeck 平板上的 root Linux 容器（构建/运行的干净环境）

> **2026-11-29 分工**：Mac 开发 Android；ARM Linux 直接在本容器里编辑、构建和验证。
> DroidDeck 会话树负责用户侧 GUI/Steam 验证，与容器不是同一个环境。
> `droidspaces run` 曾出现全命令 ENOENT：已确认是 rootfs 的 `/lib -> usr/lib` 链接消失，
> 修复见末节；谁删了链接仍未知。异常时先用 `droidspaces run -- /bin/echo ok` 验活。

DroidSpaces = 第三方 root Linux 容器运行时（OSS：github.com/ravindu644/Droidspaces-OSS），
装在 `/data/local/Droidspaces`。容器 `ubuntu26` = Ubuntu 26.04（glibc 2.43、python 3.14、
root 权限、systemd）。**与 DroidDeck 会话树是两个环境**：会话树的 hook + 安卓 app
seccomp 问题（见 droiddeck-debug SKILL §15）在这里**全部不存在**——普通 Linux 语义。
nx2Arm 的 Linux 构建线（payload 构建、host 编译、移植、运行）应在这里做。

## CLI（root；KernelSU 环境会话内亦可 su 调用）

```sh
/data/local/Droidspaces/bin/droidspaces run -- <命令>     # 在运行中的容器里执行
/data/local/Droidspaces/bin/droidspaces enter [user]      # 交互进入
/data/local/Droidspaces/bin/droidspaces show|info|pid     # 状态
/data/local/Droidspaces/bin/droidspaces start|stop          # 生命周期
```

容器：`Containers/ubuntu26/rootfs.img`（ext4 镜像挂到 /，写入持久）；配置
`container.config`（enable_android_storage=1 → FUSE 存储可见）。

## 直接在容器里开发（ARM Linux 主线）

容器内工作副本是 **`/home/zfitness/work/nx2androidX`**，不是 devtools 同步线使用的
`/opt/nx2a-data/dev/src`。Mac 继续做 Android；Linux 源码直接在容器里修改、测试和提交。
不要用“同分支”推断“同工作区”：用 `git status`、`git log` 和 ahead/behind 实查。

### 用户、root 与首次 checkout

`droidspaces run` 默认是 root；开发命令明确使用普通用户：

```sh
/data/local/Droidspaces/bin/droidspaces --name=ubuntu26 \
  --user=zfitness run -- bash -lc 'id; printf "HOME=%s\n" "$HOME"'
# 已验证：uid=1000(zfitness)，HOME=/home/zfitness
```

root 写入 `/home/zfitness` 后要把文件 `chown zfitness:zfitness` 归还。git 已存在
（实测 2.53.0）；公开仓库可用 HTTPS 直接 clone/fetch，不需要令牌：

```sh
cd /home/zfitness/work
git clone --single-branch -b feature/add-linux-launcher \
  https://github.com/zFitness/nx2androidX.git
cd nx2androidX
git config user.name zfitness
git config user.email zfitcode@163.com
```

### 容器内提交，Mac 只发布（无凭据时的已验证回传）

容器当时没有 `gh`，HTTPS push 也没有凭据；`GIT_TERMINAL_PROMPT=0` 实测只得到
`could not read Username`。不要把 token、SSH 私钥或 opencode 的 API 密码写进仓库/日志。
无凭据时用 bundle 回传，**先 fetch，再 merge FETCH_HEAD**：

```sh
# 容器：base 改成 Mac 已有、且bundle范围需要的提交
cd /home/zfitness/work/nx2androidX
git bundle create /tmp/nx2a-tablet.bundle <base>..<branch>
cp -f /tmp/nx2a-tablet.bundle /storage/emulated/0/Download/

# Mac：bundle 用绝对路径；merge 不能直接吃 bundle 文件
git bundle verify /absolute/path/nx2a-tablet.bundle
git fetch /absolute/path/nx2a-tablet.bundle <branch>
git merge --ff-only FETCH_HEAD
git push origin <branch>
```

成功判据是 `git rev-list --left-right --count @{u}...HEAD` 和远端实查；不要用
`git push ... | tail; echo $?`——那拿到的是 `tail` 的 0，不是 push 的结果。

### SSH：只作可选入口，不默认开放 LAN

- 已验证过 openssh-server + 普通用户密码登录；root 登录保持关闭。密码修改会覆盖旧哈希，
  不在文档保存密码，也不把弱密码开放到局域网。
- 实测链路是 `adb forward tcp:9022 tcp:9022` 后 `ssh -p 9022 zfitness@127.0.0.1`；
  Android root 还需到容器地址的 DNAT/MASQUERADE。桌面/容器重启后手工 NAT 会消失，
  `adb forward` 仍在不代表整条链路还在。
- `container.config` 的 `port_forwards=9022:22/tcp` 可让 Droidspaces 重建映射，但也会开放
  LAN 入口；用户最后选择 **adb-only** 并移除了该项，不能把它当当前持久配置。
- adb 序列号会随 USB/无线改变，每次先 `adb devices`，不要写死。

### opencode 与受限 sudo

已存在的安装可用下面方式自检；**不要宣称安装脚本已验证**，首次 curl 安装曾超时，
后来由用户自行装好：

```sh
/home/zfitness/.opencode/bin/opencode --version
/home/zfitness/.opencode/bin/opencode api get /api/session
```

服务地址和端口看当次状态，不写死；`~/.local/state/opencode/service.json` 含本地 API
密码，禁止打印/入库。不要把 permission 全 allow 的高风险配置当默认建议。

如确需无人值守安装构建依赖，sudoers 只允许明确命令，曾是
`zfitness ALL=(root) NOPASSWD: /usr/bin/apt-get, /usr/bin/apt, /usr/bin/dpkg`；
写后必须 `chmod 440`、`visudo -cf`，再用 `sudo -n apt-get --version` 验证。
这不是全量 NOPASSWD，新增权限仍要问用户。

### 代理与自动化环境

Ninja 开启时，容器 NAT 不自动走 Android VPN；实测可用的是 HTTP 代理
`http://172.28.0.1:17890`，它还依赖 Android 侧的动态转发。Ninja 重启后地址/端口和规则
都可能失效，不把它写成永久事实。Ninja 关闭后应回直连；若 git 仍指向失效代理：

```sh
git config --show-origin --get-all http.proxy
git config --unset-all http.proxy 2>/dev/null
git config --global --unset-all http.proxy 2>/dev/null
```

`.bashrc` 的 proxy 环境只覆盖交互 bash；`droidspaces run`、SSH/non-interactive 与 sudo
不保证继承。自动化必须显式检查当前 env，不能依赖 `.bashrc`。

## 文件进出（FUSE 桥）

- Android `/sdcard/Download` ↔ 容器 `/storage/emulated/0/Download`（双向 ✓，
  root 直写 /data/media/0 也会出现在 FUSE 视图 ✓）
- **物理 SD/TF 卡**（2026-12-01 实测）：`container.config` 加一行
  `bind_mounts=/mnt/media_rw/FB9A-DC19:/storage/sdcard1`，restart 生效
  （启动日志出现 `Setting up N custom bind mount(s)`）。注意：
  - 源必须用**裸 exfat 视图** `/mnt/media_rw/<UUID>`，不要用
    `/mnt/androidwritable/0/<UUID>`（FUSE 视图的写由 Android FUSE 守护进程按
    uid 放行，容器 uid 1000 即使有组位也被拒写；裸 exfat 按 gid 1023=ntfsusb
    放行，zfitness 已在该组 → 读写 ✓，双向回环已验证）
  - `<UUID>` 是卷 UUID：换卡/重格式化后路径会变，需同步改 config
  - 挂载为 noexec，只放数据；容器运行时拔卡会 IO 报错，重插后需 restart
  - app 可能重写 `container.config`（头部 "Generated automatically"），bind 行
    消失时按原样补回即可
- **坑**：容器有自己的 `/data/local`（与 Android 的 `/data/local` 无关）；
  `/data/local/tmp` 会被清理（分钟级）；`droidspaces run` 的 stdin 转发不完整
  （大文件截断）——传文件一律走 FUSE 桥落文件
- **坑（2026-11-28 实测）**：`droidspaces run -- <cmd> args` 只吃**单命令**——
  管道/分号/引号会被 Android shell 抢先解释、报 "Failed to execute command: No such file or directory"。
  一律 `/bin/bash -c '<整段>'`；复杂脚本走 FUSE 桥落文件再执行
- **坑（2026-11-28 实测）**：容器 rootfs 的**默认 ACL 剥文件执行位**——tar 解包/FUSE
  传入的可执行文件变 664/666。部署后按 `git ls-tree <commit> | awk '$1=="100755"'`
  清单 chmod 755 还原（62 个文件在 nx2a 三棵树里）
- 桥上传的文件**丢执行位**：解包后 `chmod 755` 补

## nx2Arm 的 Linux 构建线（payload = nx2a-dd-payload 仓库）

payload 装在容器 `/opt/nx2a`；数据在 `/opt/nx2a-data/{work,library,nxhome,firmware,tmp}`；
keys 配置 = `/opt/nx2a-data/nxhome/config.json`（keys 指向 FUSE 路径的 prod.keys）。

```sh
droidspaces run -- sh -c 'NX2A_PAYLOAD=/opt/nx2a . /opt/nx2a/bin/nx2a-env.sh && \
  /opt/nx2a/bin/nx2a-build.sh 0100B99019412000'          # 重编 host（约 1 分钟）
droidspaces run -- sh -c 'NX2A_PAYLOAD=/opt/nx2a . /opt/nx2a/bin/nx2a-env.sh && \
  /opt/nx2a/bin/nx2a-run.sh /opt/nx2a-data/library/<游戏>-data'   # 运行（窗口 + 游戏）
droidspaces run -- sh -c 'NX2A_PAYLOAD=/opt/nx2a . /opt/nx2a/bin/nx2a-env.sh && \
  /opt/nx2a/bin/nx2a-probe.sh /storage/emulated/0/Download/games/test/<游戏>'  # 全 7 阶段
```

移植全 7 阶段原生全速（maliao1 全新无缓存 ≈ 60 秒：extract 1.3GB / rewrite /
12,691 着色器翻译 / clang 181 源 / pack）。产物经 FUSE 桥回启动器库页
（chown 10284:10284 归位）。

## 图形（已实证）

- GPU：`/dev/dri/renderD128` + Mesa freedreno ICD（Adreno 原生渲染，非 virgl）
- 显示：anland Wayland 桥（`WAYLAND_DISPLAY=wayland-0`，
  `XDG_RUNTIME_DIR=/run/user/1000`）——SDL3 窗口直接上 DroidDeck 屏幕
  （`probe/sdl3_vk_clear.c`：SDL3+Vulkan swapchain 180 帧 ✓）
- Vulkan 头：用 nxnative vendored 的（注意缺
  `VK_STRUCTURE_TYPE_SURFACE_CAPABILITIES_KHR` = 公开值 1000000000，需补 define；
  Ubuntu 26.04 的 libvulkan-dev 头同样缺——新 Vulkan-Headers 的拆分行为）
- 编译器：payload 的 clang 做 port 构建 ✓；临时编译用容器 gcc（payload clang
  的 cc1 在容器内单跑会崩，走 build.py 的完整构建不受影响）

## 开发闭环工具（devtools/droidspaces_dev.py，2026-11-27）

`python3 devtools/droidspaces_dev.py sync|build|run|collect|stop|status|selftest`：
本仓库 → 容器 `/opt/nx2a-data/dev/src`（只同步变化的源文件，含未提交修改）→
build.py 增量构建 → 整包原子装入 `<包>/host/dmhost` → 经 `<包>/run.sh`（启动器
自己的入口）跑测试图或游戏 → 证据（manifest/build.log/run.log/validation.log/
截图/退出状态）落在 `.gamedump/<App>/linux-dev/<测试号>/`。构建在容器里后台跑、
短连接轮询；`stop` 只结束本工具登记的进程（诱饵同名进程不受影响，selftest 9/9）。
构建环境 = 扁平 payload 的 clang/glslc + 容器自己的库；**运行环境 = 容器自己的
loader/libc/SDL3/Vulkan/Wayland，不要带 /opt/nx2a/rootfs 的 LD_LIBRARY_PATH**
（会让 libc 从 pylibs 加载，混搭系统库，§16 的教训在容器里同样成立）。

## 全命令 ENOENT：先查 rootfs 的 `/lib`

若容器活着但 `sleep/ls` 开始 not found，随后连 `/sbin/init` 都 ENOENT，检查
`/lib -> usr/lib` 是否消失；systemd/bash/sshd 的 PT_INTERP 都指向
`/lib/ld-linux-aarch64.so.1`。只有确认链接缺失时才做下面的修复，且必须**先停容器**：

```sh
mkdir -p /data/local/tmp/rfs
mount -t ext4 -o rw,loop \
  /data/local/Droidspaces/Containers/ubuntu26/rootfs.img /data/local/tmp/rfs
ln -sfn usr/lib /data/local/tmp/rfs/lib
sync
umount /data/local/tmp/rfs
/data/local/Droidspaces/bin/droidspaces --name=ubuntu26 start
```

2026-11-28 实测修复后 `run`、sshd 与 KDE 均恢复。删除链接的人/脚本仍未确定；
若 `/lib` 存在，这条修复不适用，不要挂载后改别的东西。
