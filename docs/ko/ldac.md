# LDAC 및 오디오 설정

## WinUSB에서 LDAC 사용

WinUI 설정에서 **LDAC**를 고른 뒤 LDAC를 광고하는 헤드폰이나 DAC에 연결합니다. LDAC은 스테레오 A2DP, 44.1/48/88.2/96kHz, 16/24비트 PCM을 지원합니다. PCM 비트 깊이는 인코더 입력의 정밀도입니다.

| 품질 | 44.1/88.2kHz | 48/96kHz |
|---|---:|---:|
| 음질 우선 | 909kbps | 990kbps |
| 균형 | 606kbps | 660kbps |
| 연결 우선 | 303kbps | 330kbps |

자동 모드는 전송 큐·ACL 크레딧 대기·송신 오류·플레이아웃 지연을 기준으로 품질을 한 단계씩 조절합니다. 수동 품질은 전송 상태에 따라 자동 변경되지 않습니다. 실제 libldac 인코딩 비트레이트와 RTP 전송률은 실시간 통계에 따로 표시됩니다. 이 빌드는 Sony AOSP libldac을 정적으로 연결합니다.

LDAC 품질 변경은 현재 인코더에서 적용됩니다. 정상 적용된 코덱·품질·샘플링 주파수·PCM 비트 깊이는 장치별로 저장됩니다. 재생 버퍼 설정은 전송 시계에 점진적으로 반영됩니다. 코덱, 주파수, PCM 입력 형식과 SSC 품질·엔진 변경은 WinUI에서 자동 재연결을 요청합니다. 현재 이 경로는 AVDTP 세션을 다시 열며 기존 BTstack 컨트롤러는 재사용합니다. 기존 ACL·RFCOMM을 반드시 유지하는 인플레이스 재협상은 이 버전에 포함되지 않았습니다. 연속 조작은 병합되며 설정 적용에 실패하면 이전 프로필로 한 번 복구를 시도합니다. AAC/SBC/SSC와 LDAC의 전송 경로는 공통 PCM 볼륨과 EQ를 사용합니다.

SM-R190에는 기존 SSC 44.1kHz/192kbps 호환 정책이 적용됩니다. 높은 LDAC 설정은 수신기가 광고한 주파수와 실제 L2CAP MTU 조건을 충족해야 합니다.

## 지원 범위

| 코덱 | 이번 배포의 범위 |
|---|---|
| SBC, AAC | 기존 인코더 및 전송 경로 |
| SSC 일반 / HiFi / UHQ | 기존 장치·엔진별 제한 유지. 선택 가능한 조합은 상대 기기 capability와 엔진의 검증 범위에 따름 |
| LDAC | WinUI WinUSB 송신. 스테레오, 4개 주파수, PCM 16/24비트, 고정 품질 3종과 전송 상태 기반 자동 품질 |
| SBC XQ | Dual Channel, 44.1kHz 452kbps / 48kHz 456kbps. 상대 SEP의 bitpool 조건 필요 |
| aptX, aptX HD, aptX Low Latency | WinUI WinUSB 송신. 44.1/48kHz 스테레오, HD PCM 24비트, LL 단방향 |
| aptX Adaptive, aptX Lossless, LHDC V5 | UI에 구현 상태 표시. 선택 비활성화 |

## 참고 소스 검토

| 프로젝트 | 확인한 소스와 활용 범위 |
|---|---|
| AOSP libldac | Apache-2.0. Sony 인코더 구현의 Debian 소스 스냅샷 `ed310a0`을 고정해 사용 |
| LDACast | 지정한 URL에서 소스를 가져올 수 없어 구현과 라이선스 미확인 |
| A2DP-Bridge | MIT. `app/CMakeLists.txt`와 vendored libldac에서 Windows 정적 빌드·PCM 경로를 참고 |
| BlueCaster | MIT/Apache-2.0. Rust LDAC FFI, 패킷별 출력 샘플 타임스탬프와 ABR 코드·테스트 확인 |
| open-a2dp | MIT. Windows 커널 L2CAP 전송과 사용자 모드 서비스, 별도의 WaveRT 오디오 드라이버 확인. 오디오 드라이버에 MS-PL 자료 포함 |
| crossc | BSD-2-Clause. Windows Bluetooth 프로필 드라이버와 호스트 테스트, Linux SSC 플러그인 확인 |
| openssc | SSC 코덱 소스, PipeWire 연결 코드와 테스트 확인. 열람한 스냅샷의 최상위 라이선스 파일은 확인되지 않아 이 변경에 추가 편입하지 않음 |

각 팀의 코드 테스트는 이 프로그램의 Windows GUI 및 무선 재생을 검증하는 자료로 사용하지 않습니다. 추가 코덱은 인코더와 협상 경로를 구현했습니다. 수신기별 AVDTP 수락, 무선 패킷 시각과 장시간 재생은 실물 시험 대상입니다.

## Windows 기본 Bluetooth 백엔드 조사

Qualcomm FastConnect 7800의 기본 무선 드라이버 위에 별도의 A2DP 프로필 드라이버를 사용하는 것은 조사할 수 있습니다. OpenA2DP는 커널에서 Windows Bluetooth L2CAP 요청을 처리하고 사용자 모드 서비스로 제어와 오디오를 전달하는 예를 제공합니다. Crossc는 별도 Windows Bluetooth 프로필 드라이버로 접근합니다. 일반 사용자 모드 RFCOMM API는 AVDTP 미디어 전송용 인터페이스와 역할이 다릅니다.

별도 프로젝트에서 먼저 프로필 바인딩, 동일 헤드셋에 대한 Windows 기본 A2DP와 제3자 프로필의 소유권 전환, 시스템 오디오 엔드포인트, 설치·복구를 검증해야 합니다. 프로필 드라이버가 정해지면 사용자 모드의 SSC·LDAC 인코더, EQ와 프로필을 재사용할 수 있습니다. 제품 배포라면 Microsoft 서명 경로와 관리자 설치가 전제이며, Secure Boot를 켠 소매 빌드에서 별도 검증해야 합니다. Alternative A2DP Driver와 동일 장치에 대한 동시 바인딩이나 7800 실물 호환성은 확인하지 않았습니다.

- [Microsoft Bluetooth 프로필 드라이버 개요](https://learn.microsoft.com/en-us/windows-hardware/drivers/bluetooth/bluetooth-profile-drivers-overview)
- [Microsoft 커널 모드 서명 정책](https://learn.microsoft.com/en-us/windows-hardware/drivers/install/kernel-mode-code-signing-policy--windows-vista-and-later-)
- [OpenA2DP 드라이버 소스](https://github.com/RafiMota/open-a2dp/tree/main/driver)
- [Crossc 드라이버 소스](https://github.com/mrquantumoff/crossc/tree/main/drivers)

## 실물 확인 순서

LDAC 수신기를 연결해 자동 장치 감지와 48kHz 균형을 먼저 시험합니다. 이어서 품질 버튼을 바꿔 인코더·RTP 전송률, 큐 거부 및 링크 오류를 확인한 후 44.1/88.2/96kHz와 990kbps를 시험합니다. 코덱·주파수 변경과 복구, 장시간 재생, 절전 복귀, EQ/볼륨 동작은 A760과 실제 이어폰으로 검증합니다. SM-R190 회귀 기준은 SSC 44.1kHz/192kbps입니다.

## 스피커 음소거와 복구

시스템 루프백에서 **스트리밍 중 스피커 음소거**를 사용하면 캡처 대상 출력 장치의 기존 음소거 상태를 기억합니다. 오디오 설정을 적용하기 위해 캡처를 다시 열거나, 자동 연결을 시도하거나, 이전 설정으로 복구하는 동안 이 음소거는 유지됩니다. 사용자가 옵션을 직접 끄거나 스트리밍을 종료했을 때, 또는 연결 복구가 최종 실패했을 때 기존 상태를 복원합니다. Windows의 스피커 음량 퍼센트는 변경하지 않습니다.

프로세스 강제 종료나 시스템 장애로 정상 종료 절차가 실행되지 않으면 출력 장치가 음소거 상태로 남을 수 있습니다. 재생을 먼저 멈춘 후 Windows **설정 → 시스템 → 소리 → 출력**에서 해당 장치와 음량을 확인하고, 원래 상태가 음소거 해제였을 때만 직접 해제하세요.

배포 아티팩트의 `SPEAKER-MUTE-VERIFICATION.txt`는 Windows 오디오 엔드포인트가 CI에 있을 때 발생한 음소거 이벤트를 기록합니다. 물리 스피커와 Bluetooth 이어폰을 연결한 지속 재생 검증은 별도입니다.

## 추가 코덱과 기기 제어

코덱 메뉴에서 SBC XQ, aptX, aptX HD, aptX Low Latency 및 SSC HiFi/UHQ를 선택할 수 있습니다. 연결된 기기의 호환 capability가 없으면 해당 항목이 비활성화됩니다. Adaptive, Lossless, LHDC V5는 구현 상태를 확인하기 위한 비활성 항목입니다.

기기 제어는 연결 시 자동으로 시작합니다. AirPods Pro 후보는 이름이나 SDP Device ID를 바탕으로 탐색합니다. AAP 응답 후 확인된 항목만 표시하며, 모델 번호를 받으면 Lightning, USB-C, Pro 3을 구분합니다. Galaxy Buds 제어와 SM-R190 호환 설정은 자동으로 시도되며 기존 확인 주소는 이전 설정에서 읽습니다. [세부 지원 범위와 실물 시험 목록](../../DEVELOPMENT_TASKS.md)

## aptX Adaptive R2와 AirPods 제어 실험

- aptX Adaptive를 직접 선택하면 상대가 R2·48kHz 스테레오 능력을 광고할 때에만 협상을 시도한다. PCM은 24비트이며 한 패킷에 채널당 1200샘플과 656바이트 압축 데이터를 담는다. 전송 페이로드는 약 210kbps다. 96kHz, Adaptive 저지연, 가변 비트레이트, aptX Lossless 및 LHDC V5는 이 경로에서 제공하지 않는다.
- EQ 창의 **기기 제어 → 기기 제어 화면 진단 미리보기**에서 AirPods Pro 2·3 화면을 확인할 수 있다. 미리보기의 모든 배터리 및 설정값은 모의 데이터이며 제어 명령을 전송하지 않는다.
- 실제 연결에서는 AirPods의 응답을 받아 배터리와 소음 제어를 표시한다. 배터리 위에 마우스를 올리면 마지막 수신 시각을 확인할 수 있다. 착용 알림은 주 및 보조 이어버드 순서로 표시한다. 펌웨어별 제어 기능과 실제 AAC 동시 재생은 실물 검증 대상이다.
