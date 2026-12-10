[English](en/platform-support.md) | 한국어

# 플랫폼 지원

## 확인한 환경

| 환경 | Windows | 역할 |
|---|---|---|
| 개발 PC | Windows 11 Pro 26300.9974 x64(2026-11-13부터. 그 전에는 26200.9711), 한국어 | 실제 사용 확인. 26200.9711 때 게스트는 26100으로 보고됐다 |
| 실험실 | 26300.9974(중첩 Hyper-V VM. 2026-11-15까지는 26300.9711) | 위험한 시험을 먼저 하는 곳 |

다른 PC, 다른 에디션, 다른 언어는 아직 확인하지 않았다. 실험실 수치(시간, 메모리)는 중첩 환경 값이라 실제 PC 성능으로 보지 않는다.

## 프로파일과 실행 계약

Wintainer는 시작할 때마다 호스트를 조회하고 두 기록과 대조한다.

| 기록 | 폴더 | 뜻 |
|---|---|---|
| 관측 프로파일 | `profiles/`, 이 PC의 `profiles.local/` | 빌드, UBR, 에디션, 아키텍처, 레시피, servicing 파일 해시 |
| 실행 계약 | `contracts/`, 이 PC의 `contracts.local/` | 그 빌드에서 이미지 만들기·부팅·세션이 어디까지 확인됐는지 |

- 계약의 각 부분은 `verified` 또는 `trial`이다. `trial`이 하나라도 있으면 시험 단계 동의가 필요하다(설치로 켜져 있음, 아래).
- 지금 저장소의 계약 파일: `windows-26200.9457-x64`, `windows-26200.9711-x64`, `windows-29683.1000-x64`. 26200.9711은 모든 부분이 `trial`이다.
- 맞는 계약이 없는 빌드에서는 `qualify`가 이 PC를 검증하고 `contracts.local/`에 시험 단계 기록을 쓴다. 이 기록은 어떤 빌드도 `verified`로 만들 수 없다.

## 시험 단계(trial)

시험 단계 동의는 "이 빌드의 동작은 개발 PC나 실험실에서 시험만 했다"는 것을 알고 실행한다는 뜻이다. Wintainer를 설치한 것(이 묶음을 쓰는 것)을 그 동의로 본다.

- 처음 동의가 필요한 명령(run, gui, qualify, cleanup)에서 한 번 알리고 `<root>.launcher\cli.json`에 `"source": "install"`로 남긴다.
- 끄기: `wintainer config trial off`. 끈 뒤에는 명령마다 `--trial`을 붙인다. 다시 켜기: `config trial on`.
- 셸 하나에서만: `WINTAINER_TRIAL=1`(켬)·`0`(끔). 기록은 남기지 않는다.
- 엔진(`dbictl workspace start`)은 지금도 요청마다 `--trial-unverified-build`를 받는다. 앞단(`wintainer`)이 이 동의로 붙인다.

```powershell
wintainer run --name 보고서          # 동의는 설치로 켜져 있다
wintainer config trial off           # 끄기(그 뒤에는 run --trial ...)
```

## Windows Update

Wintainer는 Windows 빌드를 고정하지 않는다. 호스트가 업데이트되면 다음처럼 움직인다.

1. 빌드·UBR이 프로파일과 다르면(`profile_stale`) 새 `start`를 막는다.
2. servicing 파일이나 구성이 바뀌면(`file_identity_mismatch`, `environment_drift`) 새 `start`를 막는다.
3. `qualify`가 이 PC를 다시 검증한다. `run --trial`은 필요하면 먼저 자동으로 한다.
4. 새 빌드의 레이어를 새로 만든다. 옛 레이어는 `cleanup -Execute`로 지운다.

재부팅 대기 같은 큰 문제가 있으면 `qualify`도 멈춘다. 결과는 "조용히 깨짐"이 아니라 "멈추고 다시 검증"이 되도록 설계했다. 다만 함수 이름은 그대로인데 인자나 구조체가 바뀌는 경우는 이름 검사로 잡지 못하고, 실제로 VM을 켜 보는 `qualify` 자체 시험에서만 드러난다.

`wintainer prepare`는 이 재검증을 VM을 켜기 전에 미리 한다. 모아 보기 창이 열 때와 30분마다 스스로 한다.

진짜 바탕화면은 게스트의 `oobe\UserOOBE.dll`(로그인 뒤 VM을 다시 시작시킬 수 있는 OOBE 감시)에 기댄다. Wintainer는 확인해 둔 DLL의 해시를 갖고 있고, 업데이트가 이 DLL을 바꾸면 다음처럼 움직인다.

- 바탕화면을 원하는 `run`이 자격 기록의 DLL과 지금의 DLL이 다른 것을 보고 스스로 다시 검증한다. 바탕화면을 12분 유지하며 VM이 다시 시작되지 않는지 본다(알려진 가장 긴 타이머 10분을 넘긴다). 통과하면 그 PC에서는 바탕화면을 그대로 쓴다. 약 15분, DLL이 바뀔 때 한 번이다.
- 그 검증을 통과하지 않은 PC에서는 VM이 바탕화면 로그온을 받지 않는다. `run`이 이유를 말하고 프로그램 창 보기로 켠다.
- 감시 작업이 실제로 등록되는 DLL이면 VM이 전처럼 거부한다(오류 1306). 그때는 그 DLL을 확인한 새 Wintainer 판이 필요하다.
- 유지 검증은 그 PC에서 VM 한 대를 한 번 본 것이다. 새 DLL이 12분보다 긴 타이머를 가졌다면 잡지 못한다.

### 누적 업데이트와 레이어

Windows 누적 업데이트는 이 PC에 컨테이너 레이어가 둘 이상 있으면 설치되지 않는다(오류 0x8000ffff, 개발 PC와 실험실에서 관측). Windows Sandbox의 기본 레이어 하나에 Wintainer 레이어가 하나만 더 있어도 그렇다.

- `run`·`prepare`·`wintainer images`가 기다리는 업데이트와 레이어 수를 알려 준다.
- `wintainer yield`는 이 작업 폴더의 이미지를 목록으로 보여 준다. `wintainer yield -Execute`가 확인을 받은 뒤 모두 치운다. 폴더와 설정은 남는다. 업데이트를 설치하고 재부팅하면 다음 `run`이나 `prepare`가 이미지를 다시 준비한다.
- 자동 정리(`wintainer config autoclean on`)를 켠 PC에서는 켜진 VM이 없을 때 `prepare`와 마지막 VM의 `stop`이 업데이트가 남긴 옛 레이어를 지우고, 조건이 맞으면 막힌 업데이트에 스스로 비켜 준다.
- 자동 정리는 사람이 정하기 전에는 꺼져 있다. 그동안은 알려 주기만 한다. 2026-12-03부터 Wintainer가 이것을 한 번 묻는다. Windows Sandbox 기능이 켜진 PC는 Wintainer의 첫 이미지로 둘째 레이어가 생겨, 누구나 이 막힘을 만나기 때문이다.
  - 언제: 사람이 콘솔에서 실행한 `run`이 VM을 켠 뒤. 아직 아무도 정하지 않은 PC에서만 묻는다.
  - 무엇을: 업데이트가 막혔고 켜진 VM이 없을 때 Wintainer가 자기 이미지를 스스로 지워도 되는지. 지운 이미지는 다음 `run`이 다시 준비한다.
  - '예'의 범위: 이 Windows 빌드와 앞으로의 Windows 빌드. 그 뒤로는 지울 때 다시 묻지 않는다. 질문은 이 빌드에서 Wintainer의 레이어 삭제가 아직 시험 단계라는 것도 함께 말한다.
  - '아니오', '아니요', 'no'는 모두 거절이다.
  - 답은 질문에 적힌 Windows 빌드와 함께 기록된다. 답이 없으면 기록하지 않고 다음 `run` 때 다시 묻는다.
  - 나중에 바꾸기: `wintainer config autoclean on|off`.
- 같은 빌드의 이미지가 둘이 되는 경우도 있다(구성이 바뀌어 다시 검증한 뒤). 옛 것은 `wintainer images`에 "같은 빌드의 옛 이미지"로 보이고 `cleanup -Execute`로 지운다.
- Windows Sandbox 기능을 끄면(Windows 기능 켜기/끄기) 이 PC의 컨테이너 레이어가 모두 사라진다. Wintainer 이미지도 함께 사라지고, 기능을 다시 켠 뒤의 `run`이나 `prepare`가 다시 준비한다. 누적 업데이트가 받아져 설치를 기다리는 동안에는 기능을 끄지 않는다. 실험실에서 그 상태로 껐다가 다시 켜기가 두 번 실패했다(0x800f0922). 업데이트에 비켜 줄 때는 `wintainer yield`를 쓴다.
- 실험실에서는 Wintainer 이미지를 치워 Sandbox 기본 레이어 하나만 남기자 같은 업데이트가 설치됐다(26300.9711 → 26300.9974). Sandbox 기본 레이어가 둘 남은 상태에서 다음 업데이트가 통과하는지는 아직 확인하지 않았다.

## 비공개 플랫폼 의존

Wintainer는 호스트의 OS 파일을 재사용(DBI)한다. 그 경로는 Windows Sandbox 플랫폼에만 있다. 그래서 다음 비공개 경계에 기댄다.

| 영역 | 쓰는 것 | 위험 |
|---|---|---|
| VM 수명·저장소 | `cmclient.dll`의 `Cms*` 함수(CmService) | 높음 |
| 이미지 준비 | `CmsServicing*`, servicing stack, CBS 레시피 | 중간 |
| 레이어 열기·지우기 | `CmsOpenLayer`, `CmsServicingDeleteLayer` 등 | 높음 |
| 진짜 바탕화면 | 게스트 Winlogon의 한 번짜리 자동 로그온(LSA 비밀 `DefaultPassword`), 콘솔 세션의 LogonUI | 중간 |
| 창 보기·해상도(RDP) | System32 `WindowsSandboxClient.exe`와 그 RPC 인터페이스 | 중간 |
| 게스트 첫 로그온 | User OOBE 감시 작업, WNF 상태 | 중간 |
| 게스트 스냅숏 복원 대기 | WNF `WNF_CONT_RESTORE_FROM_SNAPSHOT_COMPLETE` | 중간 |
| 사용자 Sandbox 감지 | 프로세스 이름, HCS 열거(공개 API)의 Owner | 낮음 |
| 공유·장치 | 공개 HCS API(`computecore.dll`, `computestorage.dll`) | 낮음 |

- 함수 모양과 구조체 크기는 정적 분석과 실험실 디버거 관측으로 복구했다. 호출이 성공했다고 해서 서명이 맞다는 증명은 아니다.
- 이 의존은 없앨 수 없다. 공개 HCS API만 쓰려면 별도 전체 Windows 이미지가 필요하고, 그것은 이 프로젝트의 목표(설치 없는 VM)를 바꾸는 일이다.
- 그래서 **탐지(프로파일·계약), 차단(시작 멈춤), 선행 시험(실험실, `qualify`)** 으로 관리한다.

## 같이 쓰면 안 되는 것

- **Windows Sandbox**: 같은 플랫폼을 쓴다. 아래 "Windows Sandbox와 같이 쓰기"를 본다.
- **진짜 바탕화면**: PC당 VM 하나만 쓴다. 다른 VM으로 옮기려면 쓰던 VM을 끈다. 플랫폼이 VM 사이의 로그온 세션을 함께 센다. 두 번째 VM의 로그온은 원격이든 스스로든 `STATUS_REMOTE_SESSION_LIMIT`로 거부되고, 그 VM은 에이전트 연결을 잃는다(실험실 26300.9711에서 관측). Wintainer는 이 한도를 우회하지 않고, 자리를 먼저 잡아 두 번째 시도를 막는다.

## Windows Sandbox와 같이 쓰기

실험실(26300.9711, Windows Sandbox 앱 0.8.107.0)에서 2026-11-07에 확인했다. Sandbox 창은 `wsb start` + `wsb connect`로 열었다. 사용자 PC 빌드(26200)에서는 아직 확인하지 않았다.

| 상황 | 결과 |
|---|---|
| Wintainer **바탕화면 VM**이 켜진 채 Sandbox를 연다 | Sandbox 창이 "원격 환경이 로그오프되고 있습니다. 연결이 닫힙니다."로 끝난다. Sandbox 안에 로그온된 사용자가 없다(`0x80070520`). Wintainer VM은 영향이 없다(바탕화면, 새 창, 캡처 모두 정상) |
| Wintainer **프로그램 창 VM**(`run --program`, `--no-desktop`)만 켜진 채 Sandbox를 연다 | 둘 다 정상이다. Sandbox는 십여 초에 바탕화면까지 뜬다 |
| Sandbox가 켜진 채 Wintainer VM을 새로 켠다 | VM은 켜진다. 진짜 바탕화면은 건너뛴다("사용자 Windows Sandbox가 실행 중이라 진짜 바탕화면은 건너뜁니다"). Sandbox는 그대로다 |
| Sandbox가 켜져 있을 때 처음 준비·`qualify`·`cleanup` | 거부된다. Sandbox를 닫은 뒤 한다 |

- Sandbox를 쓰려면 먼저 바탕화면 VM을 끈다(`wintainer stop <VM>`). 바탕화면이 필요 없는 일은 프로그램 창 VM으로 한다.
- 실패한 Sandbox의 오류 창이 열려 있는 동안은 Wintainer가 "Sandbox 실행 중"으로 본다. 그 창의 프로세스가 남아 있기 때문이다. **닫기**를 누르면 풀린다.
- 바탕화면 VM 때문에 Sandbox가 실패하는 원인은 [진짜 바탕화면](#같이-쓰면-안-되는-것)과 같은 로그온 한도로 본다(추론).

## 다른 Windows 버전의 VM이 필요할 때

Wintainer VM의 Windows는 이 PC의 Windows와 같다. VM이 자기 이미지를 갖지 않고 이 PC의 Windows 파일을 그대로 가리키기 때문이다. 그래서 "VM만 Insider Canary로" 같은 선택은 없고, 게스트 버전을 고르는 기능은 넣지 않는다. 그런 기능은 별도의 전체 Windows 이미지를 뜻하고, 그것은 이 프로젝트의 목표(설치 없는 VM)를 바꾸는 일이다.

다른 버전이 필요하면 다음 중 하나로 한다.

| 방법 | 내용 | 주의 |
|---|---|---|
| 이 PC를 그 버전으로 | 이 PC가 Canary면 Wintainer VM도 Canary다 | Insider 빌드는 Wintainer가 기대는 비공개 경계가 바뀔 수 있다. 그러면 `qualify`가 실패하거나 진짜 바탕화면이 거부된다. 확인한 빌드는 위 표뿐이다 |
| 일반 Hyper-V VM | 그 버전의 설치 이미지로 Hyper-V VM을 만든다 | Wintainer의 기능(설치 없음, 빠른 시작, 모아 보기, AI 조작)은 그 VM에 없다 |
| 그 버전의 Hyper-V VM 안에서 Wintainer | Hyper-V VM에 그 버전을 설치하고, 그 VM 안에 Wintainer를 설치해 쓴다. 이 프로젝트의 실험실이 이 구조다 | 아래 준비가 필요하다. 중첩 환경이라 실제 PC보다 느릴 수 있다 |

세 번째 방법의 준비:

1. VM이 꺼진 상태에서 중첩 가상화를 켠다: `Set-VMProcessor -VMName <VM> -ExposeVirtualizationExtensions $true`.
2. VM 안의 Windows에서 [시작하기](getting-started.md)와 같은 순서로 Windows Sandbox 기능을 켜고 Wintainer 묶음을 쓴다.
3. 그 빌드에 맞는 실행 계약이 없으면 첫 `run`이 그 VM 안에서 스스로 검증한다(`qualify`). 검증이 실패하면 그 빌드는 아직 쓸 수 없다.
