# 누적 개발 체크리스트

기준 배포는 PR #1의 `ef3eac6` 및 Windows [배포 실행](https://github.com/imheehee/SSCOnWindows/actions/runs/46656651884)이다. 기본 SSC 및 EQ 안정 기준은 `44f69ba`, LDAC 기준은 `64b6956`이다. 미완료 항목은 후속 변경에서도 남겨 둔다.

| 요구 사항 | 상태 | 소스 및 남은 검증 |
|---|---|---|
| A760 WinUSB, RAM 패치 재사용, Secure Boot 유지, Portable/설치형 | 기존 구현 | `a760_firmware.cpp`, 기존 실측을 바탕으로 유지. USB 재연결과 절전은 실물 회귀 필요 |
| SSC, AAC, SBC, LDAC | 기존 구현 | 공통 PCM/EQ, `btstack_transport.cpp`. SM-R190 44.1kHz/192kbps 실물 회귀와 LDAC 990kbps 장시간 시험 필요 |
| aptX, aptX HD, aptX Low Latency | 구현, 실물 검증 필요 | `aptx_encoder.cpp`, libfreeaptx LGPL DLL, AVDTP SEP, raw/HD RTP 분리. LL 역방향 마이크 미구현 |
| SBC XQ | 구현, 실물 검증 필요 | SBC Dual Channel, 16 blocks / 8 subbands, 44.1kHz bitpool 38 / 48kHz bitpool 35. 실제 기기의 해당 SEP 수락 검증 필요 |
| SSC HiFi·UHQ | 일부 구현 | 기존 capability 경로와 새 UI. 백엔드와 수신기 조합별 실물 재생, SNR 및 음정 검증 필요 |
| aptX Adaptive, aptX Lossless, LHDC V5 | 미구현 | libfreeaptx는 기존 aptX/HD 엔진이다. Adaptive는 별도 Rust 인코더와 Windows/BTstack 협상 이식 필요. 해당 구현의 Lossless 지원은 확인되지 않음. LHDC V5는 Windows x64 재배포 가능 엔진·라이선스 확인 필요 |
| 코덱 UI와 자동 적용 | 일부 구현 | 지원 상태·비활성 사유, 실시간 LDAC/EQ/볼륨/버퍼, 자동 AVDTP 세션 재생성과 복구. 모든 코덱의 무중단 in-place 재협상과 팝 노이즈 실물 검증은 남음 |
| Galaxy Buds 모델 추정, 제어, SM-R190 호환 | 일부 구현 | `headset_identity.h`, `buds_protocol.h`. SM-R190는 이름과 삼성 코덱 일치 또는 기존 수동 확인 프로필로 제한. Buds2/2 Pro는 이름을 탐색 힌트로, 제조사 SDP 서비스와 실제 응답으로 제어 활성화. 다른 모델·이름 변경 기기의 SDP/PnP 기반 세부 식별은 남음 |
| AirPods Pro 2 Lightning/USB-C, Pro 3 | 일부 구현, 실물 검증 필요 | 이름 또는 Apple PnP Device ID가 후보일 때 AAP PSM 0x1001을 열고 실제 응답을 검증. 배터리(충전), 소음 모드, 대화 인지, 착용 정보 파서 포함. PnP에 식별자가 없는 기기의 세부 모델 식별, 펌웨어별 연결, 착용 기반 미디어 자동화와 고급 기능은 미확인 또는 미구현 |
| 자체 제어 연결 생명주기 | 일부 구현 | A2DP 신호 연결 단계에서 초기화. 설정 변경 중 제어 채널을 보존하고 채널 끊김을 한 번 재시도. 완전히 독립적인 제어 전용 연결 및 실물 동시 부하는 검증 필요 |
| EQ 및 스피커 음소거 | 기존 구현 유지 | `pcm_equalizer.h`, `speaker_mute.h`. 실제 스피커와 무선 장치에서 전환 중 음소거 알림을 검증해야 함 |
| Windows 기본 Bluetooth 백엔드 | 기술 검토 | Qualcomm, Alternative A2DP, Windows 시스템 설정은 기존 경로 사용. [검토 문서](docs/ko/ldac.md) |
| Windows 설치형·Portable 및 스크린샷 | CI | 빌드·배포 로그를 근거로 기록. 실제 연결 화면과 무장치 화면을 구분 |

### 상류 참고

- [libfreeaptx](https://github.com/regularhunter/libfreeaptx) LGPL-2.1-or-later의 476e2d56을 DLL로 사용한다. [libopenaptx](https://github.com/pali/libopenaptx)는 관련 호환 구현이다. [A2DP-Bridge](https://github.com/SurajaHasarinda/A2DP-Bridge), [BlueCaster](https://github.com/SeiyaFunaokaJP/BlueCaster)의 aptX 전송 구성과 SBC XQ 경로를 비교했다.
- [ntpods](https://github.com/arctumn/ntpods/blob/main/AAP%20Definitions.md), [airpods-pro-linux](https://github.com/olegoonline/airpods-pro-linux)의 공개 프레이밍과 응답 구조를 확인했다. ntpods, LibrePods, WPods, podsd, librepods-windows의 열람 버전은 GPLv3, airpods-pro-linux는 MIT이다. 이 배포의 AAP 메시지 처리는 별도로 작성했다.
- [aptx-adaptive-linux](https://github.com/AKS-Logic/aptx-adaptive-linux)의 MIT Rust `aptx-native` 구현과 C API를 확인했다. 상류의 PipeWire/BlueZ 통합과 Linux 실물 검증은 Windows 검증에 해당하지 않는다. Windows용 ABI 빌드, BTstack capability 및 패킷화, 펌웨어별 참조 시험이 남아 있다.
- LDAC, OpenA2DP, Crossc, OpenSSC, LDACast 이전 검토는 [LDAC 안내 및 참고 소스](docs/ko/ldac.md)에 있다.

### 추가 코덱 및 AAP 후속 구현

| 항목 | 구현 및 남은 검증 |
|---|---|
| aptX Adaptive | `experiments/aptx-adaptive`, `adaptive_wire.h`, `btstack_transport.cpp`. MIT 상류 f21ecec771c5b415b959c67e93aa5ed9f91ab7c7의 독립 Rust 인코더, Windows C ABI DLL, 40바이트 R2 AVDTP 설정, 48 kHz/24비트 스테레오, 25 ms, 고정 약 210 kbps. 현 단계의 실험 모드는 수동 선택이다. 실제 수신기 협상 및 RTP 클럭, R1, 다른 샘플링 주파수, LL와 가변 비트레이트는 검증 또는 구현 필요. |
| aptX Lossless · LHDC V5 | 미구현. R2 출력으로 Lossless 협상 및 무손실 조건을 충족할 수 없다. LHDC V5 Windows x64 인코더와 재배포 허용 근거는 확보되지 않았다. |
| AirPods Pro 2 Lightning/USB-C · Pro 3 | `airpods_protocol.h`, `btstack_transport.cpp`, `winui3/MainWindow.xaml.cpp`. AAP L2CAP 초기화, 배터리/마지막 보고 시각, 노이즈 제어, 대화 인지, 자동 착용 감지 설정, 개인 맞춤형 음량. 명령 성공 표시는 기기 설정 응답을 기준으로 한다. 기기가 상태를 보내지 않는 옵션은 잠긴다. 전체 모델 및 펌웨어 조합은 실물 검증 필요. |
| 착용 및 고급 제어 | AAP 착용 보고는 주/보조 이어버드 순서다. 좌우 역할 확정, 미디어 세션 소유권에 따른 일시정지/재개, 기타 고급 제어 및 펌웨어 인증은 남음. |
| 기기 제어 미리보기 | EQ 창 기기 제어 탭에서 사용. 6개 상태의 모의 데이터, 미리보기에서 명령 전송과 프로필 저장 없음. |
| 스피커 음소거 | 이전 배포에서 수정 후 사용자 확인 완료. 이번 변경에서 음소거 코드는 편집하지 않음. |

Adaptive 로컬 회귀 시험에서 상류 R2 무음 프레임의 블록 카운트 오류를 재현했다. 고정된 R2 협상 조건에서 최소 할당 필드를 사용하도록 보완한 뒤 무음, 편측 톤, 레벨을 달리한 100개 입력 프레임의 길이와 블록 수 검증에 통과했다.

### AirPods 실물 보고 후속 수정

- 이름 조회는 Inquiry EIR을 우선 사용한다. 이름이 없는 오디오 검색 결과 한 건에는 제한 시간 내 Remote Name Request를 보내고, 연결된 주소는 별도로 최대 두 번 조회한다. 늦게 받은 이름으로 UI와 저장 목록을 갱신한다.
- 늦게 완료된 Apple Device ID와 Remote Name 응답으로 AAP 연결을 시도한다. 실제 연결 중에는 EQ 진단 미리보기가 자동 해제된다. AAP 요청, 초기화 및 수신 프레임 진단을 저장할 수 있다.
- AAC는 ACL 대기, RTP 분할 및 원래 샘플 시각을 추적한다. 적체 시 새 오디오 단위 전체를 거부해 최대 대기 시간을 제한하며, 이 거부는 계속 통계에 표시된다. 장시간 재생과 실물에서의 적체 원인은 후속 확인 대상이다.
- AirPods Pro 2 및 Pro 3에서 이름과 배터리 응답, ANC/주변음 변경, AAC 동시 재생을 확인한 뒤 메인 창의 진단 로그 저장으로 결과를 수집한다. PnP와 이름이 모두 식별되지 않은 기기의 모델 지정, 추가 주변음 설정, 모델별 인증 조건은 미완료다.

### CVJ VVT-1 및 AirPods 후속 실물 보고

| 항목 | 구현 및 남은 검증 |
|---|---|
| CVJ VVT-1 | 일반 A2DP 연결 실패를 페어링/검색 오류로 단정하던 UI를 변경. A2DP 신호 실패와 타임아웃, Vendor SEP를 내보내는 로그에 추가하고 자동 모드의 SBC/AAC는 48 및 44.1 kHz 공통 조건을 각각 시도. 실제 CVJ 실패 단계와 코덱 지원은 현장 로그 필요. |
| 최초 소리 없음 | 로컬 전송이 첫 미디어 패킷을 수락한 후 재생 상태 표시. PCM 인코딩이 진행되지만 패킷이 수락되지 않으면 한 차례 세션 재생성. 패킷은 수락됐으나 이어폰에서 소리가 안 나는 경우에는 HCI 캡처와 실물 확인 필요. |
| 이름 동기화 | WinUI 목록을 주소 기반으로 갱신하고 저장된 이름을 재실행 시 표시. 검색 이후 갱신된 저장 이름도 유지. Find My 문자열로 다른 주소를 병합하지 않음. |
| AAC와 통계 | 전송 거부·지연이 있었던 세션을 정상으로 표시하지 않도록 이유를 추가. 기존 AAC의 전송 시간 및 대기열 상한 유지. 192/256 kbps 장시간 실물 검증 필요. |
| AirPods | 기존 ANC/주변음 명령 유지. 모델과 실제 AAP 응답으로 확인된 Pro 2/3의 추가 설정은 초기 값 없이도 요청 가능하며, 적용 여부는 응답으로 확인. 끄기 금지 응답은 UI에 반영. 고급 기능, 모델별 인증 및 착용 기반 재생은 미완료. |
| 볼륨 | PCM과 별도의 AVRCP 볼륨 표기 및 증감. 미응답 시 미조회로 표시. 0~+6 dB 증폭을 기기별 저장하며 20 ms 램프 및 피크 리미터 사용. 연결 시 AVRCP를 강제로 올리지 않음. 양방향 자동 동기화 미완료. |

### CVJ 0x66 및 코덱 설정 후속 작업

- 첨부 실측 로그에서 VVT-1 Remote Name은 성공한다. A2DP 신호 연결 상태 0x66은 BTstack의 `L2CAP_CONNECTION_RESPONSE_RESULT_REFUSED_SECURITY`이다. SEP 및 코덱 협상 이전 실패다. 이전 키 재사용이나 상대의 정책 중 정확한 원인은 미확정이다.
- 0x66에 한해 대상 ACL을 정리한 다음 대상 주소 하나의 표준 Bluetooth 본딩을 한 차례 새로 수행한다. 본딩이 성공해야 A2DP를 한 번 더 시도한다. HCI ACL·인증·암호화와 실패 코드를 진단 로그에 기록한다. Windows Bluetooth 보안 및 장치 드라이버에는 영향이 없다. CVJ 실물 연결과 취소 이후 재연결은 미검증이다.
- 코덱/음질 메뉴에서 자동 행을 먼저 놓고, 기존 프로필의 설정 ID와 표시 순서를 분리했다. 변동 가능 LDAC 및 AAC는 아래 목표값을 표시한다. AAC는 상대가 광고한 한도로 제한된다. 자동 LDAC 품질은 기존 ABR을 사용한다.
- AAC 처리에서 볼륨, EQ, 리미터 앞의 16비트 변환을 제거했다. FDK 경계에서 반올림과 포화로 S16으로 변환한다. 고정 FDK-AAC `machine_type.h`는 `INT_PCM=SHORT`, `SAMPLE_BITS=16`이며 24/32/Float32 인코더 입력이나 별도 AAC 백엔드는 제공하지 않는다.

| 코덱 | 현재 설정/전송률 | 인코더 PCM |
|---|---|---|
| AAC | 128/192/256 kbps 목표, 상대 최대치 제한 | 16비트, 앞단 DSP PCM 32비트 |
| LDAC | 303/606/909 (44.1/88.2 kHz), 330/660/990 (48/96 kHz), 기존 ABR | 16비트 또는 32비트 컨테이너의 24비트 |
| SBC / SBC XQ | SBC는 협상 비트풀, XQ 44.1/48 kHz에서 약 452/456 kbps 목표 | 16비트 |
| SSC 계열 | 정책·엔진·기기 제한에 따른 기존 프리셋, SM-R190 44.1 kHz/192 kbps | 32비트 컨테이너 |
| aptX / LL | 44.1/48 kHz에서 약 352.8/384 kbps | 16비트 |
| aptX HD | 44.1/48 kHz에서 약 529.2/576 kbps | 32비트 컨테이너의 24비트 |
| aptX Adaptive R2 | 실험 48 kHz 약 210 kbps | 32비트 컨테이너의 24비트 |

코덱 공통 수동 고비트레이트, 고해상도 AAC 백엔드, CVJ·AirPods 실물 검증은 남아 있다.

### 연결 안정화 및 본딩 저장

| 항목 | 원인·변경·확인 범위 |
|---|---|
| 설치형 A760 링크 키 | `initialize_btstack_locked`의 조건 때문에 설치형 A760은 메모리 저장소를 사용했다. 이제 설치형과 Portable 모두 실제 컨트롤러 BD_ADDR로 분리한 현재 Windows 사용자 DPAPI 저장소를 사용한다. 기존 단일 `link_keys.txt`는 최초로 해당 저장소를 만드는 컨트롤러에 한 차례 이전하고 보호 파일 작성 성공 뒤 원본을 정리한다. 손상 파일을 덮어쓰지 않는다. 예전 프로필의 컨트롤러 미지정 키는 자동 주입하지 않는다. |
| 페어링과 재인증 | 저장 주소로 직접 시작하며 Inquiry를 호출하지 않는다. 연결 거부 시 자동 본딩 및 키 삭제를 제거했다. 다른 컨트롤러나 예전 메모리 전용 경로에만 있던 키는 복원할 수 없다. Windows 기본 Bluetooth 저장소와 공유하지 않는다. |
| 연결 해제와 상태 | `A2dpService` 작업 스레드에서 정리가 끝난 뒤 대기 상태로 전환한다. WinUI 콜백은 세대와 현재 상태를 확인하고, AVDTP 이벤트는 CID/SEP로 확인한다. 최초 전송 확인 전에는 오디오 대기를 표시하고, 첫 로컬 송신 수락이 있으면 코덱/통계를 게시한다. |
| 수신 기기 주도 연결 | 자동 연결 활성 상태의 마지막 기기만 기존 본드와 주소를 확인하여 들어온 AVDTP 신호 연결을 채택한다. 이후 기존 송신 측 SEP 검색, 설정, 인코더, 캡처 경로를 사용한다. Windows 기본 스택의 재생은 이 프로그램의 RTP 통계로 집계하지 않는다. |
| 자동 연결과 사용자가 끊은 상태 | 시작 실패 후 5/15/30초 재시도, 링크 단절 시 최대 세 번의 직접 재연결, 마지막 기기의 수신 연결 대기. 명시적 해제·취소 시 대기와 예약을 중지. 절전 복귀 예약과 USB 재삽입 감지는 실물 검증 필요. |
| 장치 목록과 통계 | A760 준비 과정에서 등록 목록을 비우지 않고, 스트리밍 전환 시 실제 주소로 행을 갱신하고 선택한다. 미등록 상태 메시지는 현재 연결 상태 카피를 유지한다. 링크 키 원문을 출력하지 않고 HCI, AVDTP, PCM·RTP 시각을 진단 로그에 기록한다. |
| AirPods 추가 제어 | 기존 소음 제어 패킷을 유지했다. 대화 인지/착용 감지 설정/개인 맞춤형 음량에서 전송 실패, 응답 없음, 다른 설정값 수신을 구분한다. NTPods 공개 명령과 현재 0x09/0x0A·0x26·0x28 프레이밍을 대조했다. 펌웨어별 실제 변경 성공 및 기능별 인증은 미검증이며 완료 처리하지 않는다. |
| 시간 및 회귀 | PnP 대기를 오디오 협상 경로에서 분리하고 연결·Capability·START·첫 PCM/미디어 로그를 추가했다. 실물 전후 시간 비교와 네 모델의 재부팅·전원·수신 연결 회귀는 실물 검증 필요. 기존 미완료 코덱과 제어 항목은 계속 남아 있다. |

연결 해제 중에 사용자가 다시 연결을 누르면 선택된 주소를 큐에 보관하고, 기존 작업의 Idle 완료 후 연결한다. Windows DPAPI 통합 테스트는 레거시 이전, 인증 실패 경로의 키 보존, 컨트롤러 간 분리, 저장소 종료·재개, 손상 파일 보존을 확인한다. 별도 상태 테스트는 수신 기기 채택과 다른 주소·CID·UI 세대의 늦은 이벤트를 확인한다.

### 케이스·전원 복귀, AirPods 제어 응답, 버즈 기기 볼륨

| 항목 | 원인 및 수정 위치 | 남은 실물 검증 |
|---|---|---|
| 케이스 보관·수신기 전원 OFF/ON | 기존에는 AVDTP 해제를 HCI 종료 사유와 연결하지 않아 빠른 재시도를 반복했다. `btstack_transport.cpp`, `connection_session.h`, `a2dp_service.cpp`에서 현재 ACL 핸들의 종료 사유를 연동한다. 종료 사유 0x13/0x15/0x16이면 즉시 대기하고, 원인이 불명확한 단절은 최대 두 번 빠르게 재시도한다. 자동 연결 설정을 켠 경우 WinUI에서 10/30/90초 간격의 제한된 재시도와 저장 본드 기반 수신 연결을 지원한다. | 케이스, VVT-1 전원 OFF/ON, 재부팅과 USB 재삽입 이후 페어링 재사용 |
| VVT-1 수신 및 발신 연결 | 기존 대기는 수신기가 AVDTP까지 열어야 동작했다. 등록 주소와 저장된 링크 키가 일치하는 수신 ACL은 500ms 동안 상대의 AVDTP 요청을 우선한 후 발신 협상을 시작할 수 있다. 이후 기존 공통 세션과 최초 PCM·RTP 경로를 사용한다. 이전 실물 로그의 발신 0x66은 L2CAP 보안 거절로 SEP 협상 전 실패다. 동일 본드에서 현재 발생하는 원인과 성공 여부는 최신 HCI 인증·암호화·AVDTP 타임라인으로 확인해야 한다. | VVT-1 발신 및 수신 각각 확인. Windows 기본 Bluetooth 출력과 앱의 `First media accepted` 로그를 대조 |
| 목록 및 실제 스트리밍 표시 | `MainWindow.xaml.cpp`에서 검색 중에도 등록 목록과 선택을 표시하고, 앱이 첫 RTP를 받아들인 이후에만 스트리밍 통계를 표시한다. 내부 자동 재연결도 세대 번호를 바꾸므로 이전 세션의 늦은 통계가 새 세션을 덮어쓰지 않는다. | VVT-1 전원 복귀 시 선택, 코덱, RTP, 그래프 확인 |
| AirPods Pro 2/3 | `airpods_protocol.h`, `btstack_transport.cpp`, `MainWindow.xaml.cpp`에서 AAP 초기화와 실제 프로토콜 응답 또는 확인된 소음 모드 정보를 토대로 준비 상태를 WinUI DispatcherQueue에 게시한다. 배터리·착용·소음 제어·기기 볼륨 유지. 내부 자동 착용 감지, 대화 인지 및 개인 맞춤형 음량 토글은 일반 화면에서 숨긴다. 현재 소음 모드는 실제 기기 보고로 갱신한다. | L2CAP 열림→AAP 준비→UI 활성화 전후 시간, ANC·주변음·적응형·끄기와 AAC 동시 재생 확인 |
| Galaxy Buds Pro SM-R190 기기 볼륨 | `btstack_transport.cpp`와 `MainWindow.xaml.cpp`에서 AVRCP 상대 볼륨 버튼과 수신 결과 로그를 추가했다. 거절된 방향은 해당 연결에서 재시도하지 않는다. 절대 볼륨은 기기 보고값만 표시한다. | +/- 실제 음량 변화, AVRCP 응답, AirPods 절대 볼륨과 소프트웨어 음량 회귀 |
| 자동화 | `multicodec_headset_tests.cpp`에서 HCI 사유 분기와 AAP 기능 준비 조건을 검증한다. Linux에서 단위 및 협상 테스트 60개 통과. | 실물 재생, 연결 속도 및 UI 지연은 별도 측정 필요 |

### P0 VVT-1 프로필 연결과 P1 AirPods 제어 준비

| 항목 | 확인한 동작과 구현 | 검증 상태 |
|---|---|---|
| VVT-1 발신 | 이전 앱 로그에서 `0x66` L2CAP 보안 거절을 확인했다. BTstack의 같은 앱 상태 코드는 로컬 보안 수준 미충족과 원격 L2CAP 거절에서 나올 수 있다. 최신 사용자 보고에는 해당 단계의 로그가 없어 동일 코드인지 미확인. `btstack_transport.cpp`는 광고명이 VVT-1 또는 CVJ VVT-1인 경우 BR/EDR ACL을 먼저 열거나 재사용하고 동일 핸들의 기존 GAP 요구 수준 충족 이후 SDP·AVDTP를 요청한다. 재본딩, 링크 키 삭제 및 보안 하향을 요청하지 않는다. | 전송 판정 자동화와 실제 VVT-1 호환성은 별도. 실제 연결과 SBC·AAC, 광고된 aptX 계열은 실물 검증 필요. |
| VVT-1 수신 및 경로 | 저장 주소·본드로 검증한 기존 수신 AVDTP는 공통 스트리밍 경로가 채택한다. 수신 프로필이 ACL 준비 중 먼저 열리면 중복 요청을 중단한다. 연결 후 BTstack 핸들, CID, 첫 PCM, 최초 전송 및 UI 등록을 기록한다. 기본 Windows Bluetooth 재생은 BTstack 통계로 집계하지 않는다. | 전원 재인가 시 실제 출력 경로와 목록 및 통계 표시는 실물 검증 필요. |
| AirPods 제어 | 배터리·착용 응답으로 AAP가 유효해도 이전 게이트는 정확한 PnP 모델 또는 현재 소음 모드를 더 기다렸다. `airpods_protocol.h`와 `btstack_transport.cpp`에서 AirPods Pro 이름 증거와 실제 배터리 또는 착용 메시지 및 초기화 완료가 함께 확인되면 기본 ANC·주변음을 사용 가능하게 했다. 모드 선택 표시는 실제 보고를 따르며 끄기·적응형은 별도 게이트로 관리한다. | 응답 순서와 기능 게이트의 자동화 검증. Pro 2/3의 연결·재생·명령 및 활성화 시간은 실물 검증 필요. |
| 진단 | WinUI에서 진단 로그를 한 파일로 저장한다. 빌드 SHA, 컨트롤러·대상 주소, ACL 인증·암호화, L2CAP 요청·응답 수치, SEP Capability, 최초 PCM·RTP 및 UI 등록, AAP 초기화/첫 배터리/첫 착용/기능 준비/모드 보고/UI 시각을 비교할 수 있다. 링크 키 원문은 내보낸 로그에 기록하지 않는다. | 다른 ACL의 보안 이벤트, 불충분 보안, 실패, 잘린 L2CAP 패킷 및 소음 모드 미조회를 포함해 Linux 단위·협상 테스트 63개 통과. |

실물 확인은 기존 Windows 설정을 유지한 채 VVT-1 수동 SBC 연결과 전원 재인가를 각각 한 차례 수행한 뒤 진단 로그를 저장한다. `Secured AVDTP dispatch` 앞의 `GAP security`와 뒤의 L2CAP 응답 수치를 확인한다. 실제 A760 전송 여부는 같은 세션의 `First media accepted`와 `UI active BTstack stream`을 대조한다. AirPods는 EQ 창을 연 채 연결하고 `AAP L2CAP opened`, `AAP noise controls ready`, `AAP noise controls shown` 및 `AAP noise mode shown`을 대조한다.

### P0 VVT-1 Source SDP 및 SEP 시작 순서

두 USBPcap 원본을 직접 비교했다. 실패한 A760 세션 두 건 모두 ACL 연결, 인증 0x00, 암호화 0x01 및 AVDTP L2CAP 구성이 성공했다. 기존 0x66 사례는 이번 실패 지점과 별개다.

| 증거 | A760 실패 캡처 | Windows 정상 캡처 |
|---|---|---|
| Audio Source SDP 0x110A/0x0009 | 패킷 1437→1438과 2069→2070에서 `07 00 01 00 06 00 03 36 00 00 00` 반환 | 패킷 70229에서 `0x110D / 0x0103` 반환 |
| AVDTP 신호 채널 | 호스트가 먼저 PSM 0x0019를 열었다 | Source SDP 응답 뒤 수신기가 PSM 0x0019를 열었다 |
| Discover | L2CAP 설정 완료 후 약 0.2ms, `20 01` / `40 01`, 응답 없음 | 설정 완료 후 513.837ms, `00 01`, 87.600ms 뒤 SEP 7개 수신 |
| L2CAP 및 ACL | Discover ACL PB=0, 길이 6바이트. AVDTP 구성에서 수신기 MTU 895, 호스트 요청 MTU 1017. 완료 패킷 알림 확인 | Discover ACL PB=0, 길이 6바이트. 수신기 초기 요청 MTU 895 및 Flush Timeout 0xFFFF. Discover와 후속 Capability 응답은 다른 트랜잭션 레이블을 정상 사용 |
| 실제 코덱 | Discover 이후 진행하지 못함 | SBC, AAC, LDAC `0x0000012D:0x00AA`, aptX `0x0000004F:0x0001`, aptX HD `0x000000D7:0x0024`, LL 계열 `0x0000000A:0x0002` 및 `0x000000D7:0x0002`. Windows는 LDAC 설정·Open·Start 이후 미디어 전송. 앱 Adaptive 경로의 `0x000000D7:0x00AD`는 이 캡처에 없음 |

- `btstack_transport.cpp`의 이전 초기화는 `sdp_init`만 호출했으며 Source 레코드를 등록하지 않았다. `a2dp_source_sdp.c`는 BTstack의 레코드 생성기를 사용해 PSM 0x0019, AVDTP 1.3, A2DP 1.3 및 Player 기능을 장기 수명 버퍼에 등록한다. HCI 가동 전에 등록을 끝내며 종료에서 해제한다.
- `tests/integration/vvt1_source_sdp.c`는 동일 요청의 빈 응답을 재현하고, 생산 레코드 등록 후 `07 00 01 00 18 00 15 36 00 12 36 00 0F 09 00 09 36 00 09 36 00 06 19 11 0D 09 01 03 00`을 확인한다. Windows와 같은 UUID·버전을 SDP의 16비트 길이 인코딩으로 반환한다. 0x0004와 작은 MTU에서의 Continuation State도 검증한다.
- VVT-1만 같은 암호화 ACL에서 수신 AVDTP를 먼저 받을 수 있도록 500ms 유예한다. 수신 연결이 없으면 기존 발신 협상으로 전환한다. 그 기기의 신호 CID에만 Discover를 최대 500ms 유예한다. AirPods와 Galaxy Buds는 기존 SEP 발견 타이밍을 사용한다.
- 로컬에서 기존 및 신규 단위·협상 테스트 65개와 SDP 통합 테스트를 통과했다. SDP 통합 테스트는 AddressSanitizer와 UndefinedBehaviorSanitizer를 켠 상태에서도 통과했다. 원본에는 민감한 정보와 다른 USB 트래픽이 있어 저장소와 빌드 입력에서 제외했다. 통합 테스트에는 공개 SDP 요청 필드와 응답 구조만 사용했다. 새 빌드의 VVT-1 실제 오디오 및 기기별 회귀 검증은 남아 있다.

### VVT-1 설정 재협상과 LDAC 전송 포화

| 항목 | 확인한 코드 경로와 수정 | 실물 확인 |
|---|---|---|
| SBC·aptX HD를 선택해도 auto/LDAC 유지 | WinUI가 재시작을 요청한 직후 첫 전송까지 남아 있는 비스트리밍 상태를 즉시 실패로 처리해 이전 프로필을 복구했다. 시작 요청 수락과 최종 스트림 성공을 분리했다. 수동 코덱은 해당 코덱의 설정만 시도하며 지원 불가 또는 거절을 기록한다. 실패 시 마지막 정상 프로필 복구와 이유를 표시한다. | 재생 중 SBC·AAC·LDAC·aptX·HD 전환, 실패 복구 |
| Capability 요약 | BTstack의 각 SEP 응답 완료를 기록한다. 연결 화면 요약에 누락됐던 SBC XQ·aptX·HD·LL 및 광고된 Adaptive를 추가했다. VVT-1 정상 PCAP의 aptX 0x4F:0001, HD 0xD7:0024, LL 0x0A:0002와 0xD7:0002, LDAC 0x12D:00AA를 근거로 확인했다. 0xD7:00AD는 해당 캡처에 없다. | 최신 A760 세션에서도 동일 SEP가 광고되는지 확인 |
| 주파수 및 PCM | 수동 AAC/SBC의 다른 주파수 자동 선택을 제거하고, 모든 적용 코덱에서 수락된 협상 주파수를 확인한다. WASAPI는 협상 대상 속도로 공유 모드 변환을 요청한다. LDAC 24비트 경로는 기존 32비트 DSP 컨테이너를 거쳐 S24로 패킹하며, 재시작 경합 제거로 선택이 실제 프로필에 전달된다. 16비트로 경유하지 않는 패킹 테스트를 추가했다. | 384kHz Windows 설정에서 44.1/48kHz 협상과 실제 16/24비트 |
| LDAC 대기열 | 990kbps에서 인코딩 0.01ms, 대기열 62~63 및 거부 수백 회라는 실물 보고는 송신 소비가 생산을 따라가지 못한 상태다. 이전 큐에는 LDAC 시간 한도가 없었고 CAN_SEND_NOW 재요청은 AAC만 지원했다. LDAC에 시간 한도와 재요청을 적용하고, ACL 크레딧 부족은 같은 RTP 패킷을 보존한다. 수락 시 시퀀스를 진행하고, 크레딧을 기다리는 동안 기한을 넘긴 패킷은 폐기한다. 현재 상태와 누적 카운터, 대상 비트레이트와 코덱 페이로드·전송률을 구분한다. | 330/660/990kbps에서 MTU, ACL 대기/완료, 실제 폐기·전송률과 음질 확인. 컨트롤러/RF 병목 유무는 새 진단 로그로 확인해야 함 |

로컬 단위·협상 테스트 68개를 통과했다. 사용자 제공 최신 수치와 이전 Windows 정상 PCAP을 비교했다. 새 A760 실물의 ACL/RF 병목은 진단 로그의 LDAC 2초 요약, HCI 완료 이벤트, 큐 폐기 및 재시도와 함께 추적한다.

### VVT-1 전송 시계, aptX LL, Adaptive 진단

| 항목 | 확인 근거와 수정 | 남은 검증 |
|---|---|---|
| 공통 대기열 | 전송이 늦어지면 aptX 계열의 기존 재생 시계가 기준점을 뒤로 이동시켰다. PCM 생성은 계속돼 지연이 쌓일 수 있었다. 새 경로는 샘플 기준 마이크로초 시계, 짧은 전송 지연 복구, 입력 클럭 드리프트 보정 및 실제 캡처 공백 후 재시작을 사용한다. CAN_SEND_NOW 재무장과 같은 RTP 시퀀스의 크레딧 재시도를 전 코덱에 적용했다. | 각 코덱의 60초 및 10분 실물 재생. |
| aptX LL | Windows 정상 캡처에 `0xD7:0x0002`와 `0x0A:0x0002` 양쪽의 17바이트 Capability가 있었다. 확장 버퍼 및 SRA 값은 0이었다. 기존 코드가 0을 SET_CONFIGURATION에 그대로 복사한 것을 확인했다. 새 코드는 단방향 raw aptX와 4바이트 정렬을 유지하며 PipeWire 기준 최소값(목표 270, 초기 540, 정상 270, SRA 50/1)을 적용한다. 48kHz에서 최대 360샘플, 44.1kHz에서 최대 328샘플을 패킷으로 전송한다. 적용 호스트 버퍼는 최대 20ms이며 UI에서 설정값과 따로 표시한다. | Windows 캡처의 재생 코덱은 LDAC이었다. LL 실물 잡음이 버퍼 설정과 전송 주기에서 비롯됐는지 청취 및 LL 캡처로 확인해야 한다. 별도 수신기 피드백을 고안해 송신하지 않는다. |
| LDAC | 실측에서 PCM 손실 및 인코더 오류는 0이지만 ACL 대기와 인코딩 패킷 폐기가 함께 발생했다. 현재는 만료된 RTP 패킷만 폐기하고 크레딧 부족 시 동일 패킷을 보존한다. 2초 로그에 송신 샘플, HCI 완료 및 크레딧이 남아 있을 때의 호스트 대기를 구분했다. 44.1/88.2kHz는 303/606/909, 48/96kHz는 330/660/990kbps이며 두 PCM 깊이로 확인한다. 수동 품질을 자동 변경하는 경로는 없다. | 96kHz/24비트/990kbps에서 A760·수신기·RF 병목과 패킷 드롭을 재측정. |
| aptX Adaptive | 동일 캡처의 SDP/AVDTP 세션에는 `0xD7:0x00AD`가 없다. `0xD7:0x0002`는 LL, `0x12D:0x00AA`는 LDAC이다. 모든 SEP를 읽은 후 Adaptive 광고 여부, 로컬 DLL 자체 인코딩, 현재 48kHz R2 스테레오 호환 여부를 별도로 표시한다. 기존 고정 커밋의 Rust DLL은 1,200샘플/656바이트 프레임, 약 210kbps를 구현한다. | 다른 동작 모드나 펌웨어의 VVT-1 또는 0x00AD를 광고하는 수신기에서 실제 협상·음질 확인. Lossless와 추가 Adaptive 모드는 이 엔진 범위에 포함되지 않는다. |
| WinUI | 닫힌 음질 콤보가 이전 항목 텍스트를 유지하던 경로를 갱신했다. 고정 코덱은 콤보 대신 코덱별 비트레이트를 표시한다. 전송률은 최근 약 1초 집계로 표시하며 250ms 오류와 누적 오류 및 PCM·인코딩 대기열 그래프를 분리했다. | 실제 44.1↔48↔96kHz 변경, 코덱 전환 화면과 수동 LDAC 품질 유지 확인. |

LL 프레임 및 설정 참고 자료는 [PipeWire aptX](https://github.com/PipeWire/pipewire/blob/master/spa/plugins/bluez5/a2dp-codec-aptx.c)와 [BlueCaster 패킷화](https://github.com/SeiyaFunaokaJP/BlueCaster/blob/5e1a9d159f935798f031b5833befed45522e54ef/app/src/crates/pipeline/src/packetizer.rs)에서 확인할 수 있다. Adaptive 라이브러리 고정 커밋과 재배포 고지는 기존 [서드파티 라이선스](THIRD_PARTY_LICENSES.md)에 기록돼 있다.

실물 재시험에서는 균형 40ms와 같은 트랙으로 aptX LL 48kHz, aptX HD, LDAC 96kHz/24비트/990kbps를 각각 1분, 이후 10분씩 재생한다. 각 구간의 적용 버퍼, 대기열 및 폐기 증가량, 청취 결과와 저장한 진단 로그를 비교한다. LDAC에서만 폐기가 증가하면 같은 위치에서 수동 660kbps를 별도로 비교한다. Adaptive는 협상 요약에서 광고와 R2 SEP를 먼저 확인한다. 원본 PCAP은 빌드 입력과 배포 파일에서 제외했다.

로컬 C++ 단위·협상 테스트 72개를 실행했다. AddressSanitizer와 UndefinedBehaviorSanitizer를 사용한 실행도 통과했다. 10분 모델은 약 10ms PCM 배치, 150ppm 클럭 오차와 55ms 전송 중단을 포함한다. aptX LL 소프트웨어 왕복에서는 328/360바이트 패킷을 각각 999.94/1000.00Hz로 디코딩했다. 왼쪽 1kHz 테스트 동안 오른쪽 에너지는 각각 111.5/111.1dB 낮았다. Rust 인코더의 C ABI 단위 테스트도 통과했다.

Windows 정상 캡처에는 26.45초 동안 VVT-1 LDAC RTP 패킷 4,837개가 있었다. L2CAP 미디어 MTU는 895바이트였고 669/673바이트 미디어 패킷은 각각 단일 HCI ACL 전송에 들어갔다. 따라서 해당 Windows 캡처에서는 ACL 단편화가 관찰되지 않았으며, 이 수치로 앱의 A760 세션 무선 품질을 확정할 수 없다. 현재 앱의 LDAC 프레임당 128/256샘플 RTP 산정은 [Android LDAC 송신 구현](https://github.com/LineageOS/android_packages_modules_Bluetooth/blob/lineage-23.2/system/stack/a2dp/a2dp_vendor_ldac_encoder.cc#L405)을 따른다.

### VVT-1 잔여 전송 지연 및 Adaptive 재검증

| 항목 | 근거와 변경 | 실물 확인 |
|---|---|---|
| LDAC 990kbps | 사용자 재현에서 생성 목표 990kbps, 송신 페이로드 797.3kbps, ACL 대기 1,765회/재시도 0회, 최근 폐기 8회였다. 크레딧을 기다리는 경로까지 확인했지만 이 수치만으로 무선 재전송이나 WinUSB 오류를 판정할 수 없다. BTstack 재검토에서 즉시 WinUSB 송신 실패가 예약 호스트 버퍼와 ACL 크레딧을 남기고, 비동기 완료는 결과와 전송 길이를 검사하지 않는 결함을 확인해 수정했다. Windows 이벤트 큐가 낮은 인덱스를 우선하는 부분은 순환 처리로 변경했다. 수동 품질, 큐 상한과 폐기 기한은 유지했다. | 실제 990kbps 세션에서 WinUSB 완료 지연, ACL 완료 간격, 크레딧과 손실 오디오 시간을 대조. |
| aptX LL | 360샘플/7.5ms 및 383kbps 실측과 이전 소프트웨어 왕복 검증은 raw 프레임 형식에 부합한다. 지연 후 재개에서 예약 시간이 지난 raw 패킷을 즉시 연속 송신할 수 있었다. 48kHz 패킷 간 최소 5.625ms를 적용해 복구 구간의 버스트를 제한하고, 빈 큐의 입력 공백 후 기존 프리롤을 다시 적용한다. 시작 전 대기 시간은 PCM 공백 통계에서 제외한다. 별도 양방향 음성 및 검증되지 않은 피드백을 요청하지 않는다. | 22ms 수준의 현재 큐와 순간 피크 재측정. 청취 잡음 및 PCM 중단 원인을 실제 캡처와 대조. |
| Adaptive | 기존 BTstack의 10개 SEP 배열, 사용 중 SEP 제외, GetAllCapabilities 거절 후 중단, 애플리케이션의 정확히 40바이트만 허용하는 R2 파서를 수정했다. 최대 62개 유효 SEID, 중복 제외, 원격 원본 코덱 바이트, 조회 결과와 사용 중 상태를 검사한다. R2 버전 1, 48kHz, 스테레오 계열, 유효한 끝 표시를 확인한 빈 SEP만 선택할 수 있다. 48kHz/24비트 1,200샘플당 656바이트의 기존 네이티브 인코더 및 RTP 경로를 사용한다. 이전 VVT-1 정상 캡처의 전체 7개 Sink SEP에는 여전히 Adaptive ID가 없다. | VVT-1의 현재 펌웨어와 동작 모드에서 최초 연결·자동 재연결 로그 비교. Adaptive가 실제 재생되는 송신기나 수신기의 Capability가 있으면 해당 설정과 대조. |
| SBC XQ | 광고 코덱 목록과 별도로 SBC 확장 품질로 표시한다. 16블록·8서브밴드·라우드니스·듀얼 채널과 필요한 비트풀을 같은 SEP에서 검사하며, 구성 이벤트에서 해당 값이 인코더 파라미터와 일치하는 경우에만 재생을 진행한다. | 지원 및 미지원 수신기로 선택 상태와 실제 전송률 비교. |

96kHz LDAC의 인코더 호출은 채널당 128샘플(1.33ms)이다. 96kHz LDAC 프레임은 256샘플(2.67ms)이며, 990kbps에서 두 프레임을 보내면 미디어 한 패킷이 512샘플(5.33ms)을 담는다. 44.1/48kHz는 프레임당 128샘플, 88.2/96kHz는 256샘플이며, 자동 품질은 기존 요청에서만 변한다. 이제 목표, 생성, 호스트가 전송한 페이로드, RTP/raw 속도를 구분하고 폐기한 오디오 시간도 표시한다. HCI 완료는 같은 핸들의 ACL 조각 수를 뜻하며 원격 디코딩 성공을 의미하지 않는다.

최소 실물 재시험은 같은 위치와 같은 곡으로 수동 LDAC 96kHz/24비트/990kbps, aptX LL 48kHz를 60초씩 재생한 뒤 문제 조합만 10분 재생하고 진단 로그를 저장한다. LDAC 로그의 `ACL pressure`를 확인하면 WinUSB 정상 완료와 크레딧 반환 지연을 구분할 수 있다. Adaptive 확인은 VVT-1을 한 번 재연결한 뒤 `AVDTP Discover`, `AVDTP capabilities complete`, `aptX Adaptive discovery`에 남은 SEID와 결과를 비교한다. 장치에서 선택 가능한 Adaptive 모드가 있는 경우에만 전환 전후를 비교한다. 원본 PCAP이나 인증 키는 배포하지 않는다.

### 등록 장치 스마트 자동 연결 및 Adaptive 호환성 재탐색

기준 커밋은 `739da01`이다. Windows 패키지는 PR #1의 최신 CI 결과에서 확인한다.

| 항목 | 구현 및 자동 검증 | 실물 검증 |
|---|---|---|
| 스마트 자동 연결 | `auto_connect.h`, `a2dp_service.cpp`, `btstack_transport.cpp`, `MainWindow.xaml.cpp`. 기존 저장 장치와 컨트롤러의 본드를 사용한다. 신규 기본 모드는 스마트이며, 마지막 장치만과 사용 안 함도 제공한다. 구버전에서 꺼 둔 설정은 유지한다. 장치별 차단·허용·우선순위와 직접 연결을 지원한다. 자동 발신은 장치당 최대 2회이며 시도 간격은 30초다. 발신 대상이 없으면 등록 장치의 수신 연결을 대기한다. 직접 끊은 장치는 수동 연결이나 앱 재실행 전까지 자동 후보에서 제외한다. | 케이스·DAC 전원 주기, 등록 장치 간 교체, 절전 복귀. 수신 기기가 먼저 연결하지 않고 초기 발신 시도도 끝났다면 장치에서 연결을 시작하거나 앱에서 직접 연결해야 한다. |
| Adaptive 탐색 및 재생 | `btstack_discovery.cmake`, `btstack_transport.cpp`, `a2dp_service.cpp`. 일반 연결은 Get All Capabilities 우선, 수동 재탐색은 새 Discover 세션에서 Get Capabilities 우선으로 모든 Sink SEP를 조회한다. 거절 시 대체 요청을 SEP마다 최대 한 번 사용한다. 재탐색에서 호환 R2 SEP가 확인되면 네이티브 48kHz/24비트 Adaptive 인코더, AVDTP 설정과 미디어 전송을 진행한다. 조회 실패·사용 중·비호환·광고 없음은 각각 기록한다. | VVT-1의 기존 7개 SEP 캡처에는 `0xD7:0x00AD`가 없었다. 공식 사양에는 Adaptive가 명시되지만 노출 모드나 펌웨어의 차이는 확인되지 않았다. 실제 R2 협상과 청취, 초기 연결과 재탐색의 Capability 비교가 필요하다. |
| LDAC·aptX 전송 | LDAC 자동 품질은 500ms마다 시간 단위 큐, 만료 손실, ACL 대기와 송신 오류를 확인한다. 수동 990kbps에는 품질 변경을 적용하지 않는다. aptX HD는 MTU가 허용할 때 약 8ms의 오디오를 패킷 하나에 담아 48kHz에서 패킷 빈도를 초당 약 188개에서 125개로 줄인다. Low Latency는 별도의 기존 raw 패킷과 짧은 버퍼 정책을 사용한다. | VVT-1의 고정 990kbps 패킷 손실과 LL 잡음 해소는 미확인이다. Alternative A2DP와 비교할 때 송신 컨트롤러, 실제 전송률, 품질 자동 조절 및 RF 조건을 동일하게 기록해야 한다. |

재탐색은 등록 목록에서 VVT-1을 선택한 뒤 **aptX Adaptive 호환성 재탐색**을 누르면 된다. 재생 중에는 현재 재생 장치를 대상으로 한다. 스트리밍 도중 탐색에 실패하면 이전 재생 설정으로 한 번 복구한다. `AVDTP Discover`, `capabilities complete`, `Adaptive fresh probe`와 최초 미디어 로그를 저장하면 정상 연결과 비교할 수 있다. [CVJ 공식 제품 목록](https://www.cvj-audio.com/store/categories/AMPs%20%26%20DACs)

### 수신 우선 자동 연결과 Adaptive 역할·요청 비교

기준은 PR #1의 `90f42a4`이다. 사용자가 보고한 최신 요약은 VVT-1의 7개 Sink SEP 조회 완료, `advertised=0`, `incomplete=0`, 장치당 3.84초 Page Timeout이다. 이번 요청에 새 원본 로그 파일은 전달되지 않아, 상세 원인 비교에는 해당 요약, 이전 정상/실패 캡처 및 고정 소스를 사용했다.

| 영역 | 변경 및 검증 범위 | 남은 실물 확인 |
|---|---|---|
| 수신 대기 | A760 초기화 이후 동일한 WinUSB/HCI 세션에서 등록 장치의 Page Scan을 유지한다. SDP/AVDTP 수신 또는 등록 장치의 ACL 수신 후 짧은 대기에서 앱 경로로 이어진다. 수동 연결과 재생 중 연결은 다른 수신 요청이 선점하지 않는다. | 모두 꺼진 상태로 시작, AirPods 케이스 닫기·열기, VVT-1과 Galaxy Buds 교체, QCY와 Tinbuds의 실제 재연결 동작. |
| 발신 보조 및 검색 충돌 | 첫 8초 동안 무응답 장치를 찍어 연결하지 않는다. 대기 중 2.56초 Inquiry를 시작하고 이후 30초 주기로 관찰한다. 최근 응답 장치에 우선 연결하고, 응답 장치가 없으면 대기 구간당 한 번만 보조 Page를 허용한다. Peer별 실패 간격은 10/20/40/80초다. 기존 본드가 있는 수신 요청은 자동 ACL Page를 취소할 수 있다. HCI 완료 또는 검색·이름 조회 종료 전에는 새 발신을 예약하지 않는다. 로그는 Page Timeout 0x04와 명령 충돌 0x0C를 구분한다. | 취소와 수신 ACL/AVDTP가 이어지는지, 검색 직후 및 케이스 전환에 0x0C가 사라지는지. Inquiry에 응답하지 않고 먼저 페이지도 보내지 않는 장치는 보조 Page 대상에서 제외된 경우 수동 연결이 필요하다. |
| Adaptive 확인 | Bluetooth의 Qualcomm `0x000000D7:0x00AD`를 리틀엔디언으로 검사한다. R1·알 수 없는 확장·호환 R2·사용 중 SEP를 구분한다. 기존 40바이트 상한과 고정 SetConfiguration 길이를 제거하고 R2의 길이와 모드에 맞춰 구성한다. 원격 응답은 실제 Media Codec TLV가 있을 때만 조회 완료로 평가한다. 호환 R2에서만 네이티브 48kHz/24bit로 협상한다. | VVT-1이 어떤 펌웨어, 연결 방향, 원격 송신기에서 Adaptive를 노출하는지와 실제 음질. R1 인코딩과 Source Type 0 전송은 미구현이다. |
| 역할 및 거부 비교 | 일반 VVT-1 경로는 암호화 후 peer-first로 열린 채널을 채택한다. 명시적 재탐색은 local-first를 요청하되 실제 AVDTP 연결 방향을 기록한다. 동일한 SEP에서 GetCapabilities, SDP가 허용할 때 GetAllCapabilities의 Media Codec과 응답을 비교한다. SetConfiguration 거부에서 BTstack 고수준 이벤트에 없던 AVDTP category/error를 기록한다. | VVT-1 일반 연결과 재탐색 두 로그를 비교한다. 모두 Adaptive ID가 없다면, VVT-1에서 Adaptive 재생이 확인된 송신기의 Discover 및 Capability 캡처가 다음 증거다. 해당 ID를 보내지 않은 SEP에 Adaptive로 송신하지 않는다. 제조사 사양은 UI의 별도 정보로 표시한다. |

참고 자료는 [CVJ VVT-1 공식 상품 사양](https://www.cvj-audio.com/store/categories/AMPs%20%26%20DACs), [BTstack AVDTP 명령 처리](https://github.com/bluekitchen/btstack/blob/master/src/classic/avdtp.c), [aptx-adaptive-linux Capability 구현](https://github.com/AKS-Logic/aptx-adaptive-linux/blob/main/crates/spa-codec-aptx-adaptive/src/caps.rs)이다.

### 수신 세션 수명과 네이티브 Adaptive R1 / LHDC V5

기준은 `87ca1ab`이다. 최신 사용자 로그 요약에서 ACL 본드·암호화 성공 후 약 156ms에 수신 AVDTP가 종료됐다. 기존 수신 경로에는 Discover 지연이 있었고, release 처리에서 CID를 지우면서도 Discover/Open/Start 대기자를 깨우지 않았다. 기존 로그만으로 상대 기기가 끊은 이유를 확정할 수 없다.

- 등록 장치의 Page Scan은 유지한다. 자동 발신은 완료된 Inquiry에서 확인한 기기에만 허용한다. 같은 기기가 계속 보이면 한 번만 시도하고, 완전한 새 조사에서 사라졌다가 다시 보이면 재시도할 수 있다. 조사에서 보이지 않고 먼저 연락도 하지 않는 기기는 수동 연결이 필요할 수 있다. 수동 연결 요청은 검색 취소 및 완료를 기다린 뒤 우선 실행한다.
- 수신 세션의 Discover를 바로 시작한다. 이미 검증한 VVT-1 지연 예외는 기존 경로를 사용한다. 현재 CID 또는 ACL의 종료가 Discover/Open/Start 대기를 해제한다. 이전 CID의 정리는 이후에 열린 채널을 닫지 않는다. AirPods 케이스, VVT-1 전원 전환, Galaxy Buds, QCY, Tinbuds, 트레이 장시간 대기는 실물에서 확인한다.
- Adaptive R1은 같은 Qualcomm Vendor/Codec ID를 사용하지만 별도 비트스트림이다. 기존 R2 인코더와 분리한 R1 호스트 소스 타입 2를 구현했다. 네이티브 DLL은 48kHz 스테레오의 R1 672샘플/656바이트와 R2 1200샘플/656바이트를 시험한다. Source Type 0과 무손실은 범위 밖이다.
- LHDC V5는 Savitech `0x053A:0x4C35` V5 ver.1의 5ms 프레임 모드에 대해 44.1/48kHz 스테레오 16/24비트, 네이티브 AOSP C 인코더, RTP와 2바이트 LHDC 미디어 헤더를 구현했다. 수신기 P7 비트레이트 제한과 MTU를 적용한다. V2 및 V3/V4·저지연 계열은 식별/기록한다. 해당 세대의 인코딩과 실제 VVT-1 LHDC 세대는 미확인이다. V5 구현과 세대별 호환성은 별도 검증이다.
- LDAC/aptX 전송 회귀는 기존 재생 시계·패킷화·MTU·흐름 제어 시험을 실행한다. 이번 변경에서는 벤더 configuration 길이 검사와 신규 코덱 헤더를 MTU 송신 한도에 포함한다. LDAC 990kbps 고정 모드의 RF 손실과 aptX LL 잡음은 A760 실물로 확인해야 한다.

VVT-1에 실제 Adaptive 또는 LHDC가 적용된 것으로 확인되는 Android 송신기에서 개발자 옵션의 Bluetooth HCI 스누프 로그를 켠다. VVT-1을 다시 연결하고 기기 상세/개발자 옵션에서 실제 적용 코덱을 확인한 뒤 10초 재생한다. 코덱이 바뀌는지 확인하고 bugreport의 btsnoop 로그를 확보한다. 비교할 항목은 SDP 서비스 UUID·AVDTP 버전, Discover/Capability의 SEID·Vendor/Codec·전체 바이트, SetConfiguration의 전체 바이트 및 수락, Open/Start, 최초 미디어 헤더와 타임스탬프다. 로그를 공유할 때는 키·다른 기기 트래픽을 제외한다.

참고 자료는 [고정된 Adaptive R1/R2 송신 구현](https://github.com/AKS-Logic/aptx-adaptive-linux/tree/f21ecec771c5b415b959c67e93aa5ed9f91ab7c7), [LHDC V5 C 포트](https://github.com/WillyBilly06/LHDC-V5-Encoder/tree/3f9d1980fa9c57cdfb78792f9455a7dbac50edda), [Android LHDC V5 식별자](https://developer.android.com/reference/android/bluetooth/BluetoothCodecType)이다.

### 실물 회귀 · 장치 이름과 AVDTP 코덱 설정

기준 커밋은 `2261841`이다. 실물 로그에서 서로 다른 두 주소의 LDAC 연결은 각각 48kHz와 96kHz였다. QCY 연결은 VVT-1 이름과 그에 따른 연결 정책으로 시작했지만 HCI 이름 응답은 QCY로 돌아왔다. 이름이 바뀌어 보인 스크린샷만으로 장치별 설정 파일이나 본드의 덮어쓰기를 확인할 수는 없다.

| 항목 | 코드와 재현 결과 | 남은 검증 |
|---|---|---|
| 등록 기기 이름 | 수신 AVDTP 채택이 기존 Remote Name 캐시를 초기화하지 않았다. 이전 이름이 다음 연결의 주소에 쓰일 수 있었다. `session_device_name.h`와 `btstack_transport.cpp`에서 요청과 응답을 주소·CID에 묶었다. WinUI는 목록 행의 주소로 선택을 확인하고 연결 주소로만 이름을 갱신한다. 장치 검색 또는 연결에서 주소가 일치하는 새 이름을 받으면 기존 등록 이름을 복구한다. 본드와 오디오 프로필은 별도로 유지한다. | 이름이 섞인 기존 사용자 데이터로 양방향 VVT-1 ↔ QCY 전환·재실행. |
| Galaxy Buds Pro SSC | 로컬 풀 8개에 9개 SEP를 등록하다가 마지막 SSC가 빠졌다. 풀을 9개로 변경하고 LHDC를 마지막에 등록해 기존 SBC/AAC/LDAC 및 aptX 계열의 등록 순서를 복원했다. `avdtp_codec_wire_test`가 실제 BTstack 풀에서 9개를 할당한다. | SM-R190 44.1kHz/192kbps 실제 재생. |
| AirPods Pro 2 AAC / Tinbuds1 SBC XQ | AirPods는 AAC 48kHz/256kbps 설정 요청 후 시그널링이 닫혔다. Tinbuds1은 SBC XQ 48kHz 듀얼 채널 설정 이후 타임아웃이었다. QCY LDAC도 수신 세션은 타임아웃, 같은 설정의 발신 세션은 성공했다. 이 원본 로그에는 세 경우 모두 명시적 AVDTP 거부 코드가 없다. BTstack의 설정 전송 반환값 누락을 고치고 실제 PDU와 종료·타임아웃·거부를 각각 기록한다. 수신 세션에서 종료·타임아웃·로컬 상태 충돌이 발생하면 같은 설정으로 로컬 주도 시그널링을 한 번 시도한다. AAC와 SBC XQ의 설정 바이트를 BTstack 함수로 재현한다. | 상대의 채널 종료 원인과 AAC/SBC XQ/QCY LDAC의 실물 재생·재시도 성공. |
| Adaptive / LHDC | 수동 선택에는 호환 SEP 미확인, 버전 불일치, 수신 거부를 각각 표시한다. 요청한 코덱으로만 협상하며 설정 변경 실패 후 직전 재생으로 복귀할 때 실패한 요청을 함께 표시한다. 기존 Adaptive 48kHz/24비트 R1/R2 호스트 타입 2 및 LHDC V5 ver.1 인코더를 실제 협상 경로에서 사용한다. 자동 모드에는 호환 LHDC V5를 후보에 추가했다. | VVT-1의 호환 세대·소스 타입 및 실제 무선 재생. Adaptive 소스 타입 0, aptX Lossless, LHDC V2/V3/V4·LLAC 송신 구현은 미완료다. |
| 자동 연결 | 현장 확인된 등록 장치 수신 우선 흐름을 유지한다. 스트리밍 작업이 끝날 때 해당 주소가 소유한 CID만 정리한다. | 수신 채널 재시도와 AirPods → VVT-1 → Galaxy Buds 핸드오프, 장시간 대기·트레이. |

VVT-1 비교에는 개발자 옵션에서 현재 적용 코덱을 확인할 수 있는 송신기의 성공 캡처가 필요하다. Bluetooth HCI 스누프 기록을 켜고 VVT-1을 다시 연결한 뒤 실제 Adaptive 또는 LHDC가 적용된 상태에서 10초간 재생한다. SDP/AVDTP Discover·Capability·SetConfiguration·Open·Start와 첫 미디어 패킷을 포함하고, 링크 키와 관련 없는 기기의 트래픽은 제외한다.

### 진단 ZIP 및 오류 분류

- `diagnostics.cpp`의 제한된 메모리 기록에 UTC 밀리초, 실행 경과 시간, 세션·주소, AVDTP CID와 ACL 핸들(확인된 경우), 함수와 로그 수준을 기록한다. 일반/상세/프로토콜은 재시작 없이 변경한다. 최근 오류는 앞선 30초와 이후 10초의 이벤트를 최대한 보존한다. 버퍼가 가득 차거나 내보내기와 경합하는 경우 기록 누락 수를 남긴다. 파일 기록은 내보내기 요청 시 백그라운드에서 수행한다.
- `진단 ZIP 저장`에서 전체 보관 내역, 최근 오류 또는 연결 세션을 고른다. 기본 익명 내보내기에는 장치 이름을 제외하고 Bluetooth 주소에 별칭을 붙인다. ZIP에 텍스트, JSONL, 장치·코덱 상태, 오디오 CSV, 허용된 설정, 빌드 정보, 오류 요약을 넣는다. 내보내기에 원본 HCI 오디오나 인증 패킷은 사용하지 않는다. 상세 프로토콜 기록은 선택된 AVDTP 시그널링과 해석된 HCI 이벤트에 한정하며 Wireshark용 전체 btsnoop을 생성하지 않는다.
- 연결 실패와 코덱 실패 상태를 구분한다. HCI/L2CAP에서 원인이 확정되지 않는 경우 시그널링 미완료로 표시한다. 실제 SetConfiguration/Open에서 응답, 종료, 타임아웃을 따로 기록한다. 정책 유닛 테스트와 ZIP 익명화·오류 전후 기록 테스트는 하드웨어 없이 실행한다. 실제 다중 장치 전환과 추적 모드에서의 무선 재생 지연은 추가 실물 검증이 필요하다.

### dc9342c 실물 진단 ZIP 후속 수정

- `audio-stats.csv` 세션 23은 크레딧 0, HCI 완료 2,215 고정, 송신 0kbps 상태가 이어졌다. 세션 24는 완료가 다시 증가하며 회복했고 세션 29도 최종 구간에서 완료가 계속 증가했다. 전자는 실제 완료 반환 중단이고 후자는 일시적 컨트롤러 역압과 대기열 누적이다. 최초 완료 중단이 RF, 컨트롤러 또는 interrupt-IN 중 어느 지점에서 발생했는지는 기존 ZIP으로 판별할 수 없다.
- 이전 WinUSB 코드는 HCI interrupt-IN의 비정상 완료에서 콜백을 재등록하지 않았다. 이벤트 읽기를 재시도하고 실패 횟수를 별도로 센다. 미전송 버퍼와 크레딧 산정은 구분한다. 대기 중 2.5초 연속 완료가 없고 크레딧이 0일 때 해당 ACL을 종료하고, HCI 종료 확인 후 같은 오디오 설정으로 한 번 복구한다. 진행 중인 완료가 관측되는 일시적 정체에는 이 복구를 적용하지 않는다. USB OUT 성공을 크레딧 복구로 간주하지 않는다. 대기열 한도 및 고정 LDAC 설정은 유지한다.
- 등록 이름과 코덱 캐시는 다른 주소로 분리되어 있었고, ZIP의 잘못된 이름이 이번 빌드에서 새로 쓰였다는 증거는 없다. 주소가 일치하는 현재 시그널링의 Remote Name을 오디오 성공 전에 받을 수 있고, 검증된 이름 이벤트를 수신하면 등록 이름만 복구한다.
- AVRCP 볼륨은 헤드셋의 유효한 응답으로만 갱신한다. 값이 확인된 경우 절대 볼륨 명령을 우선 사용하고, 미조회 또는 명시적 미지원 후에는 가능한 AVRCP 상대 명령을 사용한다. 대상 역할에서 들어온 명령을 헤드셋 상태로 해석하지 않는다.
- AirPods 세션 8의 UI 거부는 원본에 같은 세션의 실제 Reject 페이로드가 남아 있지 않았다. 정확한 CID·SEID의 SetConfiguration/Open 오류가 있을 때만 거부를 확정하고, 확인되지 않은 수신 시그널링 실패에는 기존 동일 설정의 로컬 주도 재시도를 적용한다.
- VVT-1 Adaptive 및 LHDC 세션에는 호환 SEP가 확인되지 않았고 강제 요청을 보내지 않았다. 이미 구현된 Adaptive 48kHz/24비트 호스트 타입 2와 LHDC V5 5ms 외의 송신 경로를 선택하려면 성공한 송신기의 AVDTP Discover·모든 Media Codec Capability·SetConfiguration·Open·Start·첫 미디어가 포함된 HCI 캡처가 필요하다. LHDC 세대나 Adaptive 소스 타입이 다르면 해당 송신 비트스트림을 생성하는 배포 가능한 인코더도 필요하다.
