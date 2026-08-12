#!/usr/bin/env bash
###############################################################################
# setup.sh - Vanetza + NS-3.40 集成环境一键搭建脚本
#
# 功能：
#   1. 补齐系统依赖（Crypto++/ninja/ccache/gsl/libgcrypt 等，幂等可重复执行）
#   2. 下载 NS-3.40 与 Vanetza v3.2 源码到 third_party/
#   3. 编译安装 Vanetza 共享库
#   4. 编译 NS-3.40
#
# 用法：
#   sudo bash setup.sh            # 全量执行
#   bash setup.sh --deps-only     # 仅安装系统依赖
#   bash setup.sh --vanetza-only  # 仅编译安装 Vanetza
#   bash setup.sh --ns3-only      # 仅编译 NS-3
#   bash setup.sh --skip-deps     # 跳过依赖安装直接下载/编译
#
# 设计：脚本幂等，可安全重复执行。每步失败即退出并提示。
###############################################################################

set -euo pipefail

# ----------------------------------------------------------------------------
# 全局配置
# ----------------------------------------------------------------------------
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
THIRD_PARTY_DIR="${SCRIPT_DIR}/third_party"
NS_ALLINONE_TAR="ns-allinone-3.40.tar.bz2"
NS_ALLINONE_URL="https://www.nsnam.org/releases/${NS_ALLINONE_TAR}"
NS3_VERSION="ns-allinone-3.40"
VANETZA_REPO="https://github.com/riebl/vanetza.git"
VANETZA_BRANCH="v26.06"
JOBS="$(nproc)"
PREFIX="/usr/local"

MODE_DEPS=1
MODE_DOWNLOAD=1
MODE_VANETZA=1
MODE_NS3=1

# 解析命令行参数
for arg in "$@"; do
    case "${arg}" in
        --deps-only)   MODE_DOWNLOAD=0; MODE_VANETZA=0; MODE_NS3=0 ;;
        --vanetza-only) MODE_DOWNLOAD=0; MODE_NS3=0 ;;
        --ns3-only)    MODE_DOWNLOAD=0; MODE_VANETZA=0 ;;
        --skip-deps)   MODE_DEPS=0 ;;
        --help|-h)
            echo "用法: bash setup.sh [选项]"
            echo "  --deps-only    仅安装系统依赖"
            echo "  --vanetza-only 仅编译安装 Vanetza"
            echo "  --ns3-only     仅编译 NS-3"
            echo "  --skip-deps    跳过依赖安装"
            exit 0 ;;
        *) echo "未知参数: ${arg}"; exit 1 ;;
    esac
done

# ----------------------------------------------------------------------------
# 工具函数
# ----------------------------------------------------------------------------
log()  { echo -e "\033[1;32m[SETUP]\033[0m $*"; }
warn() { echo -e "\033[1;33m[WARN]\033[0m  $*"; }
err()  { echo -e "\033[1;31m[ERROR]\033[0m $*"; exit 1; }

# 需要 root（apt 与 /usr/local 安装必需）。当前已在 root 下，保留检查以防用普通用户误执行。
require_root() {
    if [[ "${EUID}" -ne 0 ]]; then
        err "请使用 root 权限执行（sudo bash setup.sh）"
    fi
}

# ----------------------------------------------------------------------------
# 1) 安装系统依赖（幂等）
# ----------------------------------------------------------------------------
install_deps() {
    log "==> 安装系统依赖..."
    apt-get update -y
    DEBIAN_FRONTEND=noninteractive apt-get install -y \
        build-essential \
        g++ \
        gfortran \
        python3 \
        python3-dev \
        python3-pip \
        cmake \
        ninja-build \
        ccache \
        pkg-config \
        libboost-all-dev \
        libcrypto++-dev \
        libcrypto++-utils \
        libgsl-dev \
        libgcrypt20-dev \
        libgpgme-dev \
        git \
        wget \
        curl \
        tar \
        bzip2 \
        unzip \
        mercurial \
        doxygen \
        graphviz \
        ipython3 \
        openmpi-bin \
        openmpi-common \
        openmpi-doc \
        libopenmpi-dev

    # Python 依赖（NS-3 的 ns3 命令使用）
    pip3 install --break-system-packages -q cppyy setuptools 2>/dev/null || true

    # 验证关键依赖
    log "  验证关键依赖版本："
    g++ --version | head -1
    cmake --version | head -1
    if [[ -f /usr/include/cryptopp/cryptlib.h ]]; then
        log "  [OK] Crypto++ 已安装"
    else
        err "Crypto++ 头文件缺失，请检查 apt 安装结果"
    fi
}

# ----------------------------------------------------------------------------
# 2) 下载源码
# ----------------------------------------------------------------------------
download_sources() {
    mkdir -p "${THIRD_PARTY_DIR}"
    cd "${THIRD_PARTY_DIR}"

    # --- NS-3.40 ---
    if [[ -d "${NS3_VERSION}" ]]; then
        log "  NS-3.40 已存在，跳过下载"
    else
        if [[ -f "${NS_ALLINONE_TAR}" ]]; then
            log "  已存在 ${NS_ALLINONE_TAR}，直接解压"
        else
            log "  下载 NS-3.40 ..."
            wget -q --show-progress "${NS_ALLINONE_URL}" -O "${NS_ALLINONE_TAR}" \
                || err "NS-3.40 下载失败，请检查网络或镜像"
        fi
        log "  解压 ${NS_ALLINONE_TAR} ..."
        tar -xjf "${NS_ALLINONE_TAR}" || err "NS-3.40 解压失败"
        rm -f "${NS_ALLINONE_TAR}"
    fi

    # --- Vanetza v3.2 ---
    if [[ -d "vanetza" ]]; then
        log "  Vanetza 已存在，跳过 clone"
    else
        log "  Clone Vanetza (${VANETZA_BRANCH}) ..."
        git clone --branch "${VANETZA_BRANCH}" --depth 1 "${VANETZA_REPO}" \
            || err "Vanetza clone 失败"
    fi

    # 初始化 submodule
    cd "${THIRD_PARTY_DIR}/vanetza"
    if [[ -d .git ]]; then
        log "  初始化 Vanetza submodule ..."
        git submodule update --init --recursive || warn "submodule 初始化失败（不影响核心编译，可忽略）"
    fi

    log "  源码就绪："
    log "    NS-3.40:  ${THIRD_PARTY_DIR}/${NS3_VERSION}"
    log "    Vanetza:  ${THIRD_PARTY_DIR}/vanetza"
}

# ----------------------------------------------------------------------------
# 3) 编译安装 Vanetza
# ----------------------------------------------------------------------------
build_vanetza() {
    local src="${THIRD_PARTY_DIR}/vanetza"
    [[ -d "${src}" ]] || err "未找到 Vanetza 源码，请先运行下载步骤（${src}）"
    cd "${src}"

    log "==> 编译 Vanetza ..."
    mkdir -p build
    cd build
    cmake \
        -DCMAKE_BUILD_TYPE=Release \
        -DBUILD_SHARED_LIBS=ON \
        -DBUILD_TESTS=OFF \
        -DCMAKE_INSTALL_PREFIX="${PREFIX}" \
        .. || err "Vanetza cmake 配置失败"
    cmake --build . -j"${JOBS}" || err "Vanetza 编译失败"
    log "  安装 Vanetza 到 ${PREFIX} ..."
    cmake --install . || err "Vanetza 安装失败"

    # 刷新动态链接器缓存，确保运行时能找到 libvanetza_*.so
    ldconfig

    log "  [OK] Vanetza 安装完成："
    ls -1 "${PREFIX}"/lib/libvanetza_*.so 2>/dev/null | sed 's/^/    /' || \
        warn "未在 ${PREFIX}/lib 找到 libvanetza_*.so，请检查实际安装路径"
}

# ----------------------------------------------------------------------------
# 4) 编译 NS-3.40
# ----------------------------------------------------------------------------
build_ns3() {
    local ns3_dir="${THIRD_PARTY_DIR}/${NS3_VERSION}/ns-3.40"
    [[ -d "${ns3_dir}" ]] || err "未找到 NS-3.40 源码目录（${ns3_dir}），请先运行下载步骤"
    cd "${ns3_dir}"

    log "==> 配置 NS-3.40 ..."
    # NS-3 的 ./ns3 命令默认拒绝 root 运行，通过 USER 环境变量绕过（仅检查环境变量字符串）
    export USER="ns3builder"
    # NS-3.40 的 ccache 由 CMake 自动检测，无需 --enable-ccache 参数。
    # 注意：不能直接 export CC="ccache gcc"，NS-3 会因命令含空格报错，交由 NS-3 自动处理 ccache。
    unset CC CXX

    # 优先使用 ninja 加速（NS-3 自动检测到 ninja 即使用它）
    ./ns3 configure \
        --enable-examples \
        --enable-tests \
        --enable-sudo \
        --build-profile=release \
        || err "NS-3.40 configure 失败"

    ./ns3 build -j"${JOBS}" || err "NS-3.40 编译失败"

    # 清理环境变量，避免影响后续模块编译
    unset USER

    log "  [OK] NS-3.40 编译完成"
    ls -d build/lib/libns3*.so* >/dev/null 2>&1 && \
        log "  动态库：$(ls build/lib/libns3*.so 2>/dev/null | wc -l) 个 ns3 共享库"
}

# ----------------------------------------------------------------------------
# 主流程
# ----------------------------------------------------------------------------
main() {
    log "=============================================="
    log " Vanetza + NS-3.40 集成环境搭建"
    log " 工作目录: ${SCRIPT_DIR}"
    log " 并行核数: ${JOBS}"
    log "=============================================="

    require_root
    [[ "${MODE_DEPS}"      -eq 1 ]] && install_deps
    [[ "${MODE_DOWNLOAD}"  -eq 1 ]] && download_sources
    [[ "${MODE_VANETZA}"   -eq 1 ]] && build_vanetza
    [[ "${MODE_NS3}"       -eq 1 ]] && build_ns3

    log "=============================================="
    log " 全部完成！后续步骤："
    log "   1. 进入 vanetza-ns3/ 模块目录编译集成模块"
    log "   2. 运行示例验证收发链路"
    log "=============================================="
}

main "$@"
