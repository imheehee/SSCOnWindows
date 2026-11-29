# Windows x64 설치 및 Bluetooth 드라이버 복원

## ZIP 설치

1. GitHub Actions의 **SSCOnWindows-win-x64** 아티팩트를 내려받습니다. 아티팩트 안의 `SSCOnWindows-win-x64.zip`을 새 폴더에 풉니다. 함께 제공되는 SHA-256은 PowerShell의 `Get-FileHash .\SSCOnWindows-win-x64.zip -Algorithm SHA256` 결과와 대조할 수 있습니다.
2. WinUI는 `winui\SSCOnWindows.exe`, wx GUI 및 CLI는 `wx\SSCOnWindows-0.2.0.exe`를 사용합니다. 각 실행 파일은 같은 폴더에 포함된 DLL과 리소스를 함께 사용합니다. Windows 표시 언어가 한국어이면 WinUI의 한국어 리소스를 사용합니다. 일부 기술 로그는 영어로 표시됩니다.
3. 장치 관리자에서 내장 **Qualcomm FastConnect 7800**과 USB 동글의 하드웨어 ID, 드라이버 공급자 및 버전을 기록합니다. **Alternative A2DP Driver**를 사용 중이면 현재 설정도 기록하고 Qualcomm 경로에서 재생되는지 확인합니다.
4. 시스템 정보(`msinfo32`)의 **보안 부팅 상태**가 켜짐인지 확인합니다. 앱을 실행하는 데 Secure Boot, 드라이버 서명 적용, 테스트 서명 설정을 변경할 필요가 없습니다.

## 지원 동글로 스트리밍

- 기존 WinUI 스트리밍 경로는 RTL8761BU 계열 `2357:0604` 또는 `0BDA:8771`을 대상으로 합니다. 전용 USB 동글에 정확히 대응하는 신뢰할 수 있는 서명된 WinUSB 패키지가 있을 때만 장치 관리자에서 그 동글의 드라이버를 변경합니다. 패키지가 없으면 기존 Bluetooth 드라이버를 유지합니다.
- 내장 Qualcomm 장치, Alternative A2DP Driver, 다른 USB 동글의 드라이버와 설정은 그대로 둡니다. 전용 동글이 WinUSB를 사용하면 Windows Bluetooth 설정에서 그 동글로 페어링할 수 없습니다.
- WinUI에서 **장치 검색 → 헤드셋 선택 → 연결**을 사용합니다. SSC 인코더와 Realtek 펌웨어가 필요한 경우 [기존 설치 절차](../setup.md)를 참고하세요. 테스트 ZIP에는 별도로 배포되는 펌웨어와 SSC 인코더 바이너리가 포함되지 않습니다.

## ipTIME A760 실험용 RAM 초기화

1. Windows 11 장치 관리자에서 이미 WinUSB로 연결된 `USB\VID_0BDA&PID_A760&REV_0200` 한 대를 확인합니다. 기존 장치 검색·스트리밍을 끝내고 다른 SSCOnWindows 인스턴스를 종료하세요. 동글을 물리적으로 뺐다가 다시 연결하면 콜드 상태에서 시험할 수 있습니다.
2. WinUI에서 **문제 해결 → A760 펌웨어 다운로드 및 검증**을 누릅니다. 공식 linux-firmware의 고정 커밋에서 두 파일을 HTTPS로 가져와 크기·SHA-256·epatch·config를 검사하고, 연결된 장치의 HCI, ROM 버전, Realtek 보안 프로젝트 키 ID를 확인합니다. 네트워크에서 가져오기 어렵다면 [공식 원본 커밋](https://gitlab.com/kernel-firmware/linux-firmware/-/tree/a2dcb924f0897368b0b4f305cbf9808cdda90ce0/rtl_bt)에서 받은 `rtl8761bu_fw.bin`과 `rtl8761bu_config.bin`을 한 폴더에 두고 **로컬 A760 펌웨어 검증**을 누르세요.
3. 검증을 통과하면 **실험용 RAM 초기화 시작 → RAM 로드 승인**을 누릅니다. 앱은 전용 USB 핸들을 열고 `REV_0200`, 패치 전 HCI 식별값, ROM `0x01`, 키 ID `0`을 다시 확인한 후 Project 14 / Chip ID 2 패치를 RAM에만 보냅니다. 블록의 오류·누락 또는 버전 불일치에서 즉시 중단하며 자동 재시도나 다른 장치로의 전환을 하지 않습니다.
4. 초기화 성공 조건은 마지막 블록 후의 HCI 펌웨어 버전 `0xDFC6D922`, BTstack의 HCI Reset 이후 동일한 버전, 그리고 `HCI_STATE_WORKING`입니다. **A760 로그 저장**으로 두 SHA-256, 전후 HCI/LMP, ROM·키 ID 상태, 120개 블록의 인덱스·응답과 앱 단계 기록을 텍스트로 보관합니다. 실패하면 로그를 보관하고 앱을 닫은 후 동글을 뺐다가 다시 연결하세요.
5. **장치 검색**을 누르고 페어링 모드의 Galaxy Buds Pro **SM-R190**을 선택하세요. 코덱 **SSC**, 주파수 **48 kHz**로 연결해 소리가 나는지 확인합니다. 연결을 끊은 뒤 **44.1 kHz**로 다시 시험하고, 앱에 표시된 실제 스트림·캡처 주파수와 코덱을 기록하세요. 헤드셋이 한 주파수만 광고하면 그 주파수로 협상합니다.
6. 실험 종료는 스트리밍을 끊고 앱을 닫은 다음 USB 전원을 끊습니다. 실험 선택과 링크 키는 세션 중에만 사용합니다. Qualcomm FastConnect 7800, Alternative A2DP Driver와 Secure Boot는 그대로 두세요.

WinUI 시작 시 WinUSB A760의 HCI 버전을 읽습니다. 이전 세션의 `DFC6/D922` RAM 패치가 남아 있으면 파일 조회와 블록 전송을 생략하고, BTstack HCI Reset 후 같은 버전을 다시 확인합니다. 확인된 미패치 장치는 **A760 자동 초기화**를 켰을 때만 `%APPDATA%\A2DPWB\a760-firmware`의 두 파일을 검증해 적용합니다. 시작 시 캐시가 없거나 손상됐으면 중단합니다. 수동 다운로드 또는 로컬 검증으로 캐시를 준비할 수 있으며, 수동 다운로드도 해시가 맞는 캐시 파일은 재사용합니다. **마지막 연결 장치 자동 연결**은 A760이 `HCI_STATE_WORKING`에 도달한 뒤 실행됩니다.

ROM 진단만 다시 하려면 **A760 HCI 진단**을 사용하거나 다음과 같이 CLI 출력을 저장합니다.

```powershell
Start-Process .\wx\SSCOnWindows-0.2.0.exe -ArgumentList '--diagnose-a760' -Wait -RedirectStandardOutput .\a760.txt
```

사용자 제공 Windows 11 실측에서 WinUSB, HCI `0x1001`, ROM `0xFC6D → 0x01`까지 확인됐습니다. 이번 앱에서 실행하는 RAM 전송·리셋·검색·페어링·가청 재생은 실물 검증 단계입니다. [펌웨어 비교](../compatibility.md)

## 삼성 SSC 인코더 설치 및 연결 전 테스트

WinUI에서 **SSC 인코더 설치 및 설정**을 열고 실행 방식을 선택하세요. **인코더 파일 선택 및 설치**에서 직접 확보한 `libScalable_Encoder.so`를 선택하면 설치 콘솔이 열립니다. 콘솔의 설치 질문에 답한 뒤 창을 닫고, **실행 환경·의존성·포트 진단 → 연결 전 SSC 인코더 자체 테스트** 순으로 실행합니다. 자체 테스트는 선택된 방식으로 실제 PCM 프레임을 보내 SSC 데이터가 돌아오는지 확인하고 데몬을 종료합니다. 스트리밍에서는 앱이 데몬을 시작하고 세션이 끝나면 종료합니다.

인코더는 소유한 Galaxy의 시스템/vendor 이미지에서 적법하게 확보한 **ARM64 ELF `libScalable_Encoder.so`**를 사용합니다. 이미지에 따라 `vendor/lib64` 또는 추출한 Bluetooth APEX 내부에서 찾습니다. 테스트 ZIP에는 삼성 인코더가 들어 있지 않습니다.

### WSL2 + QEMU

- `wsl -l -v`에서 Ubuntu가 버전 **2**로 표시되는지 확인합니다. 필요한 경우 Windows PowerShell에서 `wsl --install -d Ubuntu`를 실행하고 Ubuntu 초기 설정을 완료합니다. 기본 배포판이 다르면 WinUI를 실행하는 PowerShell에서 `$env:SSC_WSL_DISTRO = 'Ubuntu'`를 설정합니다.
- 설치 콘솔은 Ubuntu의 `gcc`, `qemu-user`, `libc6-arm64-cross`가 없을 때 apt 설치를 제안합니다. 바이너리는 `~/ssc/blob/libScalable_Encoder.so`에, 데몬·헬퍼·shim은 `~/ssc/openssc/build_blob/`에 설치됩니다. 구버전 데몬이 이미 설치된 경우 이 빌드의 설치 메뉴에서 다시 빌드합니다.
- 데몬은 WSL 루프백의 TCP `20248`에만 바인딩합니다. Windows에서 연결하지 못하면 WSL의 localhost 전달과 이전 SSC 데몬이 포트를 점유하는지 확인하세요. 방화벽이나 드라이버 서명 설정을 변경할 필요는 없습니다.

### Windows + Qiling

- [Python 설치 프로그램](https://www.python.org/downloads/windows/)으로 Python 3.14와 `py` 런처를 준비합니다. 설치 콘솔이 `py -3.14 -m pip install --user qiling`을 제안합니다.
- 설치 콘솔에서 신뢰할 수 있는 ARM64 rootfs 폴더를 지정합니다. 기존 저장소 체크아웃의 `tools\ssc_daemon\rootfs`에 `helper\ssc_blob_helper`, `shims\libc.so`, `lib\ld-linux-aarch64.so.1`, `lib\aarch64-linux-gnu` 등의 런타임이 있습니다. 설치 프로그램은 이 폴더의 `helper`, `shims`, `lib`만 복사하고, 직접 선택한 인코더만 `%LOCALAPPDATA%\SSCOnWindows\encoder\rootfs\blob\libScalable_Encoder.so`에 배치합니다. 데몬은 `%LOCALAPPDATA%\SSCOnWindows\encoder\sscblobd.py`입니다.
- 콘솔 설치를 직접 실행할 경우, 압축 해제 폴더에서 다음 명령을 사용합니다. Python/Qiling 또는 WSL 설치와 스크립트 실행은 현재 Windows 정책이 허용하는 범위에서 진행하세요.

  ```powershell
  .\tools\ssc_setup.ps1 -Engine WSL2 -Blob 'C:\SSC\libScalable_Encoder.so'
  .\tools\ssc_setup.ps1 -Engine Qiling -Blob 'C:\SSC\libScalable_Encoder.so' -Rootfs 'C:\SSCOnWindows\tools\ssc_daemon\rootfs'
  ```

### `error.encoder_init` 또는 인코더 없는 연결

`error.encoder_init`은 A2DP 코덱을 설정한 다음 선택한 인코더의 초기화 함수가 실패했다는 뜻입니다. SSC에서는 이전 빌드가 WSL/네이티브 프로세스 시작, 의존성, TCP 연결 실패를 한 상태로 표시했습니다. 주어진 로그만으로 어느 단계였는지 판별할 수 없습니다. 이번 빌드에서는 파일, 환경, 포트, 실제 프레임 생성 실패를 구분합니다. **SSC 준비 없이 Bluetooth 오디오를 시험하려면 코덱을 AAC 또는 SBC로 고른 뒤 연결**하세요. 이 선택은 SSC 데몬을 시작하지 않습니다.

## Windows Bluetooth 드라이버 복원

1. SSC 스트리밍을 중지하고 앱을 종료합니다. 장치 관리자에서 기록해 둔 **USB 동글의 하드웨어 ID와 장치 인스턴스**를 확인합니다.
2. 해당 USB 동글의 **속성 → 드라이버 → 드라이버 롤백**을 사용합니다. 롤백이 비활성화돼 있으면 **드라이버 업데이트 → 내 컴퓨터에서 드라이버 찾아보기 → 컴퓨터의 사용 가능한 드라이버 목록에서 직접 선택**에서 기존 서명된 Bluetooth 드라이버를 선택하거나 제조사의 공식 설치 프로그램을 사용합니다. A760의 경우 ipTIME의 BT60XR/BT60XR-A 공식 드라이버를 사용할 수 있습니다. [ipTIME 설치 안내](https://iptime.com/support/qna/900664)
3. 동글을 다시 연결하고 Windows가 재부팅을 요청하면 재부팅합니다. 장치 관리자에서 원래 공급자·드라이버와 경고 표시를 확인합니다. Windows Bluetooth 설정에서 다시 페어링하고 오디오를 재생합니다.
4. 내장 Qualcomm의 기존 연결, Alternative A2DP Driver를 통해 선택한 오디오 설정과 재생, `msinfo32`의 Secure Boot 상태를 각각 확인합니다. 다른 장치의 드라이버를 삭제하거나 시스템 전체의 Bluetooth 드라이버 패키지를 제거할 필요는 없습니다.

## 검증 범위

Windows CI의 컴파일, 단위 테스트, ZIP 검사가 통과하더라도 A760 RAM 패치와 BTstack 초기화, 검색·페어링, SM-R190의 44.1/48 kHz 오디오, Qualcomm 및 Alternative A2DP Driver 동작, Secure Boot 상태에서의 드라이버 복원을 실물 Windows PC에서 확인해야 합니다.

### Ubuntu 최신 버전과 PowerShell에서 설치가 중단될 때

- QEMU는 Ubuntu에서 `sudo apt update` 후 `sudo apt install gcc libc6-dev qemu-user libc6-arm64-cross`로 준비합니다. `qemu-user-static`이 가상 패키지로 표시되는 Ubuntu에서도 이 명령을 사용할 수 있습니다. 패키지에 `qemu-user-binfmt`가 포함되거나 별도로 설치되어 있어도 데몬은 `qemu-aarch64`를 직접 실행합니다. 일반적인 설치에 binfmt 등록은 필요하지 않습니다.
- PowerShell이 스크립트 실행을 거부하면 `Get-ExecutionPolicy -List`로 어떤 범위에서 제한하는지 확인합니다. `RemoteSigned` 아래에서 다운로드 표시 때문에 차단된 경우 출처와 스크립트 내용을 확인한 뒤 해당 파일에만 `Unblock-File -LiteralPath .\tools\ssc_setup.ps1`을 적용할 수 있습니다. 조직에서 정책을 관리하는 PC는 관리자가 승인한 설치 방법을 사용하세요.
- 기존 WSL 데몬에는 새 TCP 쓰기 경로가 없으므로 WinUI 설치 메뉴에서 재설치해 데몬을 다시 빌드한 뒤 자체 테스트를 실행하세요.

### A760 및 Galaxy Buds Pro 실물 재검증

1. SSC 192 kbps로 44.1 kHz와 48 kHz를 각각 재생합니다. 각 속도에서 30분 이상 재생한 뒤 평균·최대·P95·P99, 시간 초과, PCM 드롭, 전송 재동기화를 기록합니다. 버퍼를 저지연·균형·안정성 우선으로 바꾼 뒤 재연결해서 같은 구간을 비교합니다.
2. SSC 연결을 끊은 뒤 AAC 44.1/48 kHz 및 SBC를 각각 새로 연결합니다. 거부 시 진단 로그의 SEP, 협상 요청 필드, AVDTP 응답을 함께 저장합니다. 헤드셋이 광고한 주파수와 채널 중 양쪽에서 지원하는 설정을 사용합니다.
3. 연결 실패 뒤 USB를 유지한 채 다시 검색합니다. A760 자동 초기화를 선택한 경우 콜드 상태에서 시작해 해시 검사와 RAM 패치 로그를 확인합니다. 마지막 장치 자동 연결도 별도로 켜서 두 옵션을 함께 검증합니다.

### SSC 44.1/48 kHz 음정과 재생 시간 측정

1. ZIP을 푼 폴더의 PowerShell에서 `py .\tools\ssc_tone.py generate .\ssc-48.wav --rate 48000`을 실행합니다. `--rate 44100`으로 비교용 파일도 만듭니다. 신호는 1 kHz 10초이며 앞뒤에 0.5초 무음이 있습니다.
2. WinUI에서 같은 주파수로 재연결한 뒤 WAV를 재생합니다. Windows 믹스, 캡처, 인코더, 협상 주파수와 진단 로그의 SSC AVDTP 설정 및 두 RTP 타임스탬프를 확인합니다. PCM 프레임은 채널당 864샘플이고, RTP 증가량도 864입니다. 프레임 간격은 44.1 kHz에서 약 19.59ms, 48 kHz에서 18.00ms입니다.
3. 헤드셋 소리를 마이크로 녹음해 정수 PCM WAV(16/24/32비트)로 저장합니다. 녹음 앞뒤에 무음을 남기고 주변 소음은 줄입니다. `py .\tools\ssc_tone.py measure .\recording.wav`에서 약 1000 Hz와 10초인지 확인합니다. 48 kHz 샘플을 44.1 kHz 클럭으로 재생하는 경우 약 919 Hz와 10.88초가 예상됩니다. Windows 루프백을 별도로 녹음하면 헤드셋 이전 구간도 비교할 수 있습니다.
4. 일반 48 kHz·192 kbps는 `0x18`, HiFi 48 kHz·192 kbps는 `0x0C`, 44.1 kHz 기본 모드는 `0x28`을 사용합니다. 진단 로그에는 실제 프레임 접두부와 헤더가 나타내는 비트레이트·순번·예상 길이가 표시됩니다. 44.1/48 kHz의 192 kbps 프레임은 모두 F3, 484바이트이므로 두 주파수는 AVDTP 설정으로 구분합니다. [공개 SSC 비트스트림 분석](https://github.com/WillyBilly06/samsung-ssc-decoder/blob/b9425314ccf961599ac16d14a14d907e679eb559/docs/bitstream.md)

### SM-R190의 일반 SSC와 HiFi 비교

WinUI의 **48 kHz 자동**은 같은 SEP에 광고된 플래그를 확인해 HiFi를 우선 선택합니다. **48 kHz SSC**와 **48 kHz HiFi**는 각각 지정한 모드만 요청합니다. 이전 세션을 끊고 같은 음원·192kbps로 각각 연결한 뒤, 진단 로그에서 SEP별 capability와 실제 수락된 설정을 저장합니다. `0x08`까지 광고했다면 일반은 `0x18`, HiFi는 `0x0C`입니다. `0x08`이 없으면 해당 모드의 상한은 128kbps입니다. 이번 빌드는 기존 WSL 데몬과 헬퍼를 그대로 사용하므로 **재설치가 필요하지 않습니다**.

#### 삼성 스마트폰의 실제 AVDTP 설정 채집

1. Galaxy S26에서 개발자 옵션의 **Bluetooth HCI 스누프 로그**를 켭니다. 메뉴가 있으면 전체 로그를 선택합니다. Bluetooth를 껐다 켜고 SM-R190을 다시 연결해 음악을 재생합니다. 연결 시점 이전부터 캡처해야 협상이 남습니다.
2. USB 디버깅으로 연결한 PC에서 `adb bugreport ssc-phone.zip`을 실행합니다. 압축 안에서 `btsnoop_hci.log`를 찾아 Wireshark로 엽니다. 파일 위치와 제공 여부는 Android/One UI 버전 및 스누프 모드에 따라 다릅니다.
3. Wireshark의 `btavdtp` 필터에서 헤드셋의 Get (All) Capabilities와 폰의 Set Configuration 및 Accept를 비교합니다. Media Codec 항목에서 `75 00 00 00 03 01` 뒤의 플래그 바이트와 ACP SEID를 기록합니다. 미디어에서 연속 RTP 타임스탬프와 첫 프레임 길이도 기록합니다. 폰이 실제로 사용한 모드를 확인하려면 설정 이름 대신 이 값을 사용합니다. 캡처를 끝낸 뒤 스누프 로그를 끕니다. [SSC AVDTP 공개 분석](https://github.com/WillyBilly06/samsung-ssc-decoder/blob/b9425314ccf961599ac16d14a14d907e679eb559/docs/a2dp.md)

#### 설치한 S26 인코더를 Bluetooth와 분리해 검증

Ubuntu WSL에서 아래 명령으로 공개 참조 디코더를 빌드합니다. 마지막 명령은 ZIP을 푼 폴더에서 실행하며, 입력 파일은 기존 SSC 설치 경로를 사용합니다.

```bash
git clone https://github.com/WillyBilly06/samsung-ssc-decoder.git ~/ssc/reference-decoder
git -C ~/ssc/reference-decoder checkout --detach b9425314ccf961599ac16d14a14d907e679eb559
cmake -S ~/ssc/reference-decoder -B ~/ssc/reference-decoder/build
cmake --build ~/ssc/reference-decoder/build --target ssc_dec_tool
python3 tools/ssc_tone.py probe-wsl ./ssc-probe --decoder ~/ssc/reference-decoder/build/ssc_dec_tool
```

이 명령은 설치한 헬퍼를 직접 실행합니다. 44.1/48kHz 초기화에 각각 동일한 스테레오·24비트·192kbps 조건을 전달하고 F3·484바이트 프레임을 검사합니다. 각 스트림을 참조 디코더의 두 재생률로 각각 해석해 WAV, 주파수, 활성 재생 시간을 남깁니다. **48kHz 초기화 → 48kHz 참조 디코딩**에서 약 1,000Hz·10초이고 Buds 녹음에서만 약 918.75Hz·10.88초라면 AVDTP 설정과 Buds 재생률 해석을 우선 비교합니다. 참조 디코딩에서도 주파수가 어긋나면 설치한 바이너리의 초기화와 인코딩 경로가 조사 대상입니다. [참조 디코더 빌드 안내](https://github.com/WillyBilly06/samsung-ssc-decoder/tree/b9425314ccf961599ac16d14a14d907e679eb559)

### WinUI 재생 음량, 버퍼와 실시간 통계

- **재생 음량**은 앱의 PCM 감쇠 값입니다. 재생 중 바로 반영하고 짧게 보간해 급격한 레벨 변화를 줄입니다. 100%가 원본 레벨이며, 슬라이더 이동은 이어폰으로 AVRCP 음량 명령을 보내지 않습니다. 마지막 슬라이더 값은 WinUI가 다시 시작할 때 복원합니다.
- **재생 버퍼 목표**는 RTP 전송을 시작하기 전에 쌓아 두는 미디어 시간입니다. 저지연 16ms, 균형 40ms, 안정성 80ms 또는 수동 10–150ms를 고를 수 있습니다. **적용 중**은 현재 연결에 전달한 목표를 뜻하며, 실시간 통계의 PCM ms는 인코더 앞 PCM 대기열의 점유량입니다. 버퍼 변경은 연결 초기에 적용합니다. **적용하고 다시 연결**을 눌러 현재 장치에 새 설정을 적용할 수 있습니다.
- 그래프는 최근 60초에서 각 250ms에 완료된 인코딩의 평균과 최대를 표시합니다. 점선은 해당 연결의 프레임 처리 한도입니다. PCM 손실, 전송 오류, 큐 거부 및 전송 지연은 별개로 표시됩니다. 앱의 전송 통계로 이어폰에서 나온 실제 음정이나 재생률을 측정할 수는 없습니다.

### 자동 주파수와 재생 경계 진단

- 기본 주파수 **자동 (장치별 최적 설정)**은 SSC 선택 시 광고된 SEP를 확인해 UHQ → HiFi → 일반 48kHz → 44.1kHz 순으로 연결을 시도합니다. AVDTP 설정이 거부되면 해당 세션을 닫고 다음 후보를 시험합니다. 호환되는 SSC 후보를 찾지 못하면 광고된 AAC/SBC를 시험합니다. 수동 모드는 연결 시 지원 여부를 확인합니다.
- SM-R190 호환성 제한은 확인 가능한 모델명이나 1세대 기본 이름에 적용됩니다. 다른 이름으로 바꾼 장치는 자동 식별되지 않을 수 있으므로 44.1kHz를 직접 선택할 수 있습니다.
- 잡음이나 한쪽 재생을 재현하면 **진단 로그 저장**으로 첫 인코딩 프레임의 PCM 형식, 좌우 피크, RTP 값, WASAPI 불연속 및 50ms 이상 PCM 공급 중단을 기록할 수 있습니다. 일시정지도 공급 중단으로 기록될 수 있습니다. 페이드나 추가 무음 프레임을 삽입하지 않습니다. 볼륨을 바꿀 때만 PCM 게인을 보간합니다. 재연결은 새 인코더 상태와 비운 PCM·RTP 상태에서 시작합니다.

### 트레이, 장치별 호환성 및 실물 녹음

- WinUI 설정에서 **닫을 때 시스템 트레이로 숨기기**, **Windows 시작 시 실행**, **시스템 트레이에서 시작**을 설정할 수 있습니다. 기존 WinUI를 다시 실행하면 열린 인스턴스를 복원합니다. Windows 시작 등록은 현재 사용자에게만 적용됩니다. 시작 단계의 마지막 장치 연결이 실패하면 15초 뒤 한 번만 재시도합니다.
- Galaxy Buds Pro(SM-R190)가 별칭으로 표시된다면 장치를 선택하고 **선택한 장치는 Galaxy Buds Pro(SM-R190)입니다**를 켭니다. 주소별 규칙을 저장하므로 이후에 이름을 얻지 못해도 일반·마지막 장치·시작 자동 연결에서 44.1kHz SSC를 선택합니다.
- 볼륨은 PCM 감쇠로만 제어합니다. 진단 로그는 설정이 안정된 다음 프레임의 게인, 전후 RMS와 수신한 AVRCP 값을 기록합니다. AVRCP 명령은 보내지 않습니다. 0/1/5/10/25/50/75/100%를 비교할 때는 같은 1kHz 신호를 재생하고 각 구간을 잠시 유지합니다.
- 잡음 조사 시 **진단용 SSC 초기 128프레임 저장**을 켠 뒤, 공유할 수 있는 테스트 음원으로 연결을 시작합니다. 연결 종료 후 진단 로그에 기록된 `%APPDATA%\A2DPWB\ssc-probe-…` 폴더에 캡처, 게인 전후 PCM, SSC 프레임과 포맷이 남습니다. 기본값은 꺼짐입니다. 참조 디코더로 복원한 PCM의 RMS, 피크와 낮은 레벨 분포는 `python3 tools/ssc_tone.py inspect-stream <폴더> --decoder <ssc_dec_tool>`로 비교합니다. PCM과 SSC 파일에는 시험 음원의 내용이 들어 있습니다.
- 설치한 삼성 바이너리의 입력 비트 깊이를 격리해서 비교하려면 기존 `probe-wsl`에 `--bits 16` 또는 `--bits 24`를 지정합니다. 이 시험은 WSL 데몬 및 실제 연결 설정을 변경하지 않습니다.

### SSC 비트레이트와 RTP 전송률

- 자동은 현재 협상한 모드와 RTP 페이로드 MTU 안에서 호환 기준 비트레이트를 선택합니다. 기본 SSC는 최대 192kbps이며, `0x08`이 없는 기본 모드는 최대 128kbps입니다. 안정성 우선은 기본 SSC 128kbps 또는 UHQ 152kbps부터 선택합니다. 음질 우선과 수동의 실험용 상위 프리셋은 별도 체크박스로 허용할 수 있습니다. SM-R190과 레거시 SSC의 한도는 이 옵션으로도 해제되지 않습니다.
- 표시되는 **인코더 kbps**는 SSC 설정값입니다. **RTP 전송 kbps**는 BTstack이 성공으로 반환한 바이트를 기준으로 RTP 헤더를 포함해 계산합니다. 무선 재전송이나 이어폰의 실제 수신률은 포함하지 않습니다.
- 44.1kHz의 192/229/250/256kbps는 참조 프레임과 12바이트 RTP 헤더를 합쳐 각각 496/588/628/642바이트입니다. 250kbps는 현재 44.1/48kHz 연결에 사용하는 프리셋 목록에 없습니다. 사용자가 설치한 인코더는 연결 없이 `probe-wsl --kbps 229`, `250` 또는 `256`으로 확인할 수 있습니다. 인코딩 및 참조 디코딩 성공만으로 실제 이어폰의 호환성을 판정할 수 없습니다.
