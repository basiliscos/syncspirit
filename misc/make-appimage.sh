#!/usr/bin/sh

if [ -z "$1" ]; then
    echo "Usage: make-appimage.sh path/to/app/application"
    exit 1
fi

LINUXDEPLOY_VERSION="1-alpha-20251107-1"
LINUXDEPLOY_SHA256="c20cd71e3a4e3b80c3483cef793cda3f4e990aca14014d23c544ca3ce1270b4d"
RUNTIME_VERSION="20251108"
RUNTIME_SHA256="2fca8b443c92510f1483a883f60061ad09b46b978b2631c807cd873a47ec260d"

APP_PATH=$1
APP=$(basename $APP_PATH)
APP_DIR="AppDir-$APP/usr/bin"
WORK_DIR="AppDir/$APP_DIR"
echo $WORK_DIR

rm -rf "$WORK_DIR"
mkdir -p "$WORK_DIR"
strip --strip-all $APP_PATH

#cp $APP_PATH "$WORK_DIR"
echo "now at: `pwd`"
cp ../misc/$APP.sh "$WORK_DIR"

cd "AppDir"

mkdir -p "$APP_DIR/usr/share/syncspirit"
cp -r ../../misc/resources "$APP_DIR/usr/share/syncspirit"

LINUXDEPLOY="linuxdeploy-${LINUXDEPLOY_VERSION}-x86_64.AppImage"
if [ ! -e "./$LINUXDEPLOY" ]; then
    echo "going to download linux-deploy ${LINUXDEPLOY_VERSION}..."
    wget -O "$LINUXDEPLOY" "https://github.com/linuxdeploy/linuxdeploy/releases/download/${LINUXDEPLOY_VERSION}/linuxdeploy-x86_64.AppImage" || exit 1
    echo "${LINUXDEPLOY_SHA256} ${LINUXDEPLOY}" | sha256sum -c - || { rm -f "$LINUXDEPLOY"; exit 1; }
    chmod +x "$LINUXDEPLOY"
    rm -rf squashfs-root
    "./$LINUXDEPLOY" --appimage-extract > /dev/null
fi

RUNTIME="runtime-${RUNTIME_VERSION}-x86_64"
if [ ! -e "./$RUNTIME" ]; then
    echo "going to download appimage runtime ${RUNTIME_VERSION}..."
    wget -O "$RUNTIME" "https://github.com/AppImage/type2-runtime/releases/download/${RUNTIME_VERSION}/runtime-x86_64" || exit 1
    echo "${RUNTIME_SHA256}  ${RUNTIME}" | sha256sum -c - || { rm -f "$RUNTIME"; exit 1; }
fi
export LDAI_RUNTIME_FILE="$(pwd)/$RUNTIME"

DESKTOP_FILE="../../misc/$APP.desktop"
ADD_DESKTOP_FILE=""
if [ -e "$DESKTOP_FILE" ]; then
    ADD_DESKTOP_FILE="-d $DESKTOP_FILE"
fi

ICON_FILE="../../misc/resources/icons/$APP.png"
ADD_ICON_FILE=""
if [ -e "$ICON_FILE" ]; then
    ADD_ICON_FILE="--icon-file $ICON_FILE"
fi

export LD_LIBRARY_PATH="$(pwd)/squashfs-root/usr/lib:${LD_LIBRARY_PATH:-}"
./squashfs-root/AppRun  -l`g++ -print-file-name=libstdc++.so.6` --custom-apprun "../../misc/$APP.sh" -v 2 --appdir "$APP_DIR" --output appimage -e "$APP_PATH" $ADD_ICON_FILE $ADD_DESKTOP_FILE
cd ..
