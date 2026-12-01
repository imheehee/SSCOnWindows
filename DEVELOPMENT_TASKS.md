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
