@echo off

setlocal
REM this builds libjpeg-turbo and replaces the libs in the JPEGView src folder

SET XSRC_DIR=%~dp0..\..\src
SET XLIB_DIR=%~dp0..\third_party\libjpeg-turbo
SET XOUT_DIR=%~dp0libjpeg-turbo

IF EXIST "%XOUT_DIR%" (
	rmdir /s/q "%XOUT_DIR%"
	IF ERRORLEVEL 1 exit /b 1
)

echo + Looking up NASM
where nasm.exe
IF ERRORLEVEL 1 (
	echo !!! NASM isn't required for building but highly recommended for speed improvements. !!!
	echo NASM isn't found on path!
	IF /I "%~1" NEQ "nonasm" (
		echo pass in parameter "nonasm" to skip this check
		exit /b 1
	)
)

call :BUILD_COPY_JPEGT x64 lib64
IF ERRORLEVEL 1 exit /b 1


echo === HEADER FILES ===
echo Copying 'extras\third_party\libjpeg-turbo\' to 'src\JPEGView\libjpeg-turbo\include\'
copy /y "%XLIB_DIR%\src\jerror.h" "%XSRC_DIR%\JPEGView\libjpeg-turbo\include\"
copy /y "%XLIB_DIR%\src\jmorecfg.h" "%XSRC_DIR%\JPEGView\libjpeg-turbo\include\"
copy /y "%XLIB_DIR%\src\jpeglib.h" "%XSRC_DIR%\JPEGView\libjpeg-turbo\include\"
copy /y "%XLIB_DIR%\src\turbojpeg.h" "%XSRC_DIR%\JPEGView\libjpeg-turbo\include\"

exit /b 0





:BUILD_COPY_JPEGT

REM so the environments don't pollute each other
setlocal

SET XBUILD_DIR=%XOUT_DIR%\%1
SET XZLIB_BUILD_DIR=%XOUT_DIR%\zlib-%1

mkdir "%XBUILD_DIR%" 2>nul
mkdir "%XZLIB_BUILD_DIR%" 2>nul

call "%~dp0vs-init.bat" %1

REM Since libjpeg-turbo 3.2, the TurboJPEG library reads and writes PNG files with libspng, which needs zlib. Its own
REM copy of zlib would be put into turbojpeg-static.lib and clash with the zlib that JPEGView links for libpng
REM (build-libpng.bat, same zlib submodule), so TurboJPEG is built against that zlib instead (WITH_SYSTEM_ZLIB=1).
REM Only the headers and a library to configure against are needed here: JPEGView links zlib.lib of libpng.
pushd "%XZLIB_BUILD_DIR%"
cmake.exe -G"NMake Makefiles" -DCMAKE_MSVC_RUNTIME_LIBRARY="MultiThreaded" -DCMAKE_BUILD_TYPE=Release "%~dp0..\third_party\libpng\zlib"
IF ERRORLEVEL 1 exit /b 1
nmake.exe
IF ERRORLEVEL 1 exit /b 1
copy /y "%~dp0..\third_party\libpng\zlib\*.h" "%XZLIB_BUILD_DIR%\"
IF NOT EXIST "%XZLIB_BUILD_DIR%\libzs.lib" (
	echo zlib static library libzs.lib not built!
	exit /b 1
)
popd

REM the CMake files of libjpeg-turbo 3.2.1 do not pass the include directory of the system zlib to libspng
SET INCLUDE=%XZLIB_BUILD_DIR%;%INCLUDE%

pushd "%XBUILD_DIR%"
cmake.exe -G"NMake Makefiles" -DCMAKE_BUILD_TYPE=Release -DWITH_SYSTEM_ZLIB=1 -DZLIB_INCLUDE_DIR="%XZLIB_BUILD_DIR%" -DZLIB_LIBRARY="%XZLIB_BUILD_DIR%\libzs.lib" "%XLIB_DIR%"
IF ERRORLEVEL 1 exit /b 1
nmake.exe
IF ERRORLEVEL 1 exit /b 1

popd

REM copy the libs over
REM error checking if a copy fails... throws error to caller
copy /y "%XBUILD_DIR%\turbojpeg-static.lib" "%XSRC_DIR%\JPEGView\libjpeg-turbo\%~2\"
IF ERRORLEVEL 1 exit /b 1

copy /y "%XBUILD_DIR%\jconfig.h" "%XSRC_DIR%\JPEGView\libjpeg-turbo\include\"
IF ERRORLEVEL 1 exit /b 1

exit /b 0
