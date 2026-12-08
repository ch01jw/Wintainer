# 구조

Wintainer는 호스트 프로그램, broker, 게스트 프로그램으로 나뉜다. VM의 이미지와 수명은 Windows Sandbox 플랫폼(CmService, HCS)이 맡고, Wintainer는 그 플랫폼에 무엇을 만들지 요청하고 자기가 만든 것을 기록·정리한다.

## 구성요소

```mermaid
flowchart TB
    subgraph Host["호스트(사용자 PC)"]
        MCP["wintainer-mcp.ps1<br/>MCP 서버(stdio)"]
        CLI["wintainer.ps1 / wintainer-core.ps1<br/>실행기"]
        GUI["wintainer-gui.exe<br/>모아 보기"]
        BR["dbictl workspace serve<br/>broker"]
        GC["GuestControl.exe<br/>조작 도우미"]
        DV["DbiView.exe<br/>앱 창 보기"]
        MCP -->|"명령줄을 json 출력으로 실행"| CLI
        CLI --> BR
        GUI --> BR
        BR --> GC
    end
    subgraph Platform["Windows Sandbox 플랫폼"]
        CMS["CmService<br/>(cmclient.dll Cms*)"]
        HCS["HCS<br/>(computecore.dll)"]
    end
    subgraph Guest["VM(게스트)"]
        BOOT["DbiBoot.exe<br/>레이어 안 부트스트랩"]
        AG["WorkspaceAgent.exe<br/>캡처·입력·실행·작업(job)"]
        SES["WorkspaceSession.exe<br/>로그온·세션"]
    end
    BR -->|"저장소·VM 만들기"| CMS
    BR -->|"공유·장치 추가"| HCS
    GC <-->|Hyper-V socket| AG
    DV <-->|Hyper-V socket| AG
    BOOT --> AG
    AG --> SES
```

| 구성요소 | 위치 | 역할 |
|---|---|---|
| `dbictl` | `src/native/cli` | 명령줄. `workspace serve`로 broker가 된다 |
| `dbi_core` | `src/native/{common,inspect,image,runtime,orchestrator}` | 호스트 조회, 프로파일·계약 대조, 이미지 준비, VM 수명, broker |
| 실행기 | `scripts/dbi-workspace.ps1`, `scripts/wintainer.ps1` | 사람이 쓰기 쉬운 단계로 `dbictl`을 묶는다 |
| MCP 서버 | `scripts/wintainer-mcp.ps1` | AI 도구가 stdio로 시작하는 서버. 도구 호출마다 실행기 명령줄(`wintainer.ps1`)을 `--json`으로 실행하고 그 결과를 돌려준다. [AI 도구 연결(MCP)](mcp.md) |
| `Wintainer.exe` | `src/host/Wintainer` | 모아 보기 창(묶음에서는 `wintainer-gui.exe`) |
| `DbiView.exe` | `src/host/DbiView` | RDP 없이 에이전트의 화면 채널로 VM 화면을 보여 주는 창 |
| `GuestControl.exe` | `src/host/GuestControl` | broker가 job에 묶어 띄우는 조작 도우미 |
| `DbiBoot.exe` | `src/guest/DbiBoot` | 레이어에 들어가는 유일한 제품 파일. 붙은 에이전트를 찾아 시작한다 |
| `WorkspaceAgent.exe` | `src/guest/WorkspaceAgent` | 게스트 에이전트. 캡처, 입력, 프로그램 실행, 공유 드라이브 문자, 작업(job: 출력을 돌려주는 실행과 복사, `guest_jobs.hpp`) |
| `WorkspaceSession.exe` | `src/guest/WorkspaceSession` | 로그온 세션 준비, 첫 로그온 처리 |
| `GuiProbe.exe` | `src/guest/GuiProbe` | 캡처·입력이 실제로 되는지 확인하는 작은 Win32 앱 |
| 실험 도구 | `src/lab/*` | 개발과 실험실 검증용. 배포 묶음에 넣지 않는다 |

## 시작 흐름

```mermaid
sequenceDiagram
    participant U as 사용자/AI
    participant L as 실행기
    participant B as broker
    participant P as CmService·HCS
    participant G as 게스트 에이전트
    U->>L: wintainer run --name 보고서
    L->>B: workspace start (named pipe)
    B->>B: 호스트 조회, 프로파일·계약 대조
    alt 이 빌드의 레이어가 없음
        B->>P: 레이어 준비(servicing stack, 수 분)
    end
    B->>P: 저장소(VM 쓰기 디스크) 만들기
    B->>P: VM 만들기와 시작
    B->>P: 게스트 프로그램 공유 붙이기
    P-->>G: 부팅, DbiBoot가 에이전트 시작
    G-->>B: Hyper-V socket으로 준비 알림
    B-->>L: Running, AI 에이전트 준비
    L->>B: -v 공유 붙이기
    L-->>U: 다음 명령 안내
```

1. **검사**: 호스트의 빌드·UBR·에디션·언어·패키지와 servicing 파일 해시를 읽는다. `profiles/`와 `contracts/`, 이 PC의 `profiles.local/`·`contracts.local/`에서 맞는 기록을 찾는다. 맞는 계약이 없거나 시험 단계면 `--trial` 동의를 요구한다.
2. **레이어**: 이미지 키(OS 빌드, 언어, 패키지 상태, 레시피, servicing 지문)로 기존 레이어를 찾는다. 없으면 만든다. PID, 시각, 경로, 실행 중 VM ID는 키에 넣지 않는다.
3. **VM**: VM마다 저장소를 새로 만들고, 그 위에 VM을 만들어 시작한다. 여러 VM이 한 레이어를 같이 쓴다.
4. **에이전트**: 게스트 프로그램은 레이어가 아니라 VM을 켤 때 붙는 공유 폴더로 들어간다. 에이전트를 바꿔도 레이어를 다시 만들 필요가 없다.
5. **세션**: 에이전트가 로그온 세션을 준비한다. 진짜 바탕화면을 쓰는 VM은 콘솔 계정으로 스스로 로그온한다. 에이전트가 한 번짜리 자동 로그온을 걸고 로그온 화면을 닫은 뒤, 로그온이 되면 설정을 되돌리고 비밀번호를 다시 바꾼다. 호스트는 그 전에 PC의 바탕화면 자리를 잡아 두 번째 로그온을 막는다.

## 게스트 에이전트의 작업(job)

출력을 돌려주는 `exec`와 `cp`의 VM 안 복사는 오래 걸릴 수 있다. 그런데 에이전트는 요청을 한 번에 하나씩 처리하고, 호스트의 조작 호출 하나는 몇 초 안에 답을 받아야 한다. 그래서 이 둘은 에이전트 안에서 작업(job)으로 돌고, 호스트가 그 상태와 출력을 나눠서 읽어 온다(`src/guest/WorkspaceAgent/guest_jobs.hpp`).

| 요청 | 하는 일 |
|---|---|
| `exec_start` | 프로그램을 시작한다. 표준 출력과 표준 오류는 에이전트가 읽는 파이프이고, 입력(stdin)은 비어 있다 |
| `copy_start` | 호스트가 그 VM과 공유한 폴더와 VM 안의 한 곳 사이를 복사한다. 호스트는 공유의 ID와 그 안의 이름 하나만 준다. 공유의 경로는 에이전트가 만든다 |
| `job_status` | 작업의 상태와, 프로그램 출력의 다음 부분을 돌려준다 |
| `job_kill` | 프로그램과 그 프로그램이 시작한 것을 끝낸다. 복사는 취소한다 |
| `job_release` | 호출자가 그 작업을 더 읽지 않는다고 알린다(시작만 한 창 프로그램). 기록을 지우고 출력을 더 보관하지 않는다. 프로그램은 계속 돈다 |

- 시작 요청에는 호출자가 고른 이름표(token)를 붙일 수 있다. 같은 이름표로 다시 시작을 요청하면 처음 만든 작업을 답한다. 답을 받지 못한 호출자가 다시 물어도 일이 두 번 시작되지 않는다.
- 출력은 호출자가 아직 읽지 않은 부분부터 스트림마다 4 MB까지 보관한다. 프로그램이 읽어 가는 것보다 빨리 쓰면 가장 오래된 읽지 않은 출력을 버리고, 몇 바이트였는지 상태에 적는다. 읽는 쪽이 사라져도 프로그램은 멈추지 않는다.
- 작업 기록은 32개까지 둔다. 새 작업은 끝난 작업의 자리를 쓴다. 모두 아직 돌고 있으면 시작을 거절한다.
- 복사는 이미 있는 파일을 바꿔 쓰고, 링크를 따라가지도 만들지도 않으며, 자기 원본 안으로는 복사하지 않는다.
- 실행기 쪽 흐름(`scripts/dbi-workspace.ps1`): `exec`는 `exec_start` 뒤 `job_status`를 되풀이해 출력을 읽고, 시간 제한이 지나면 `job_kill`을 보낸다. `cp`는 실행기 폴더 아래의 VM별 전송 폴더를 공유한 뒤 `copy_start`를 보낸다. [명령](cli.md#cp)

## 상태

```text
Image:   Planned → Building → Materialized → BootValidated → Retired
VM:      Preparing → Created → Booting → Running → Stopping → Stopped
공통:    Failed(원인 기록) · NeedsReconcile(결과가 불분명 → 실제 자원과 대조)
Session: GuestReady → LoggedOn → DesktopReady → CaptureReady · InputReady → AutomationReady
Viewer:  Disconnected · Connected · Visible (VM·세션과 따로 움직인다)
```

- `Running`만으로 캡처가 된다고 보고하지 않는다. `AutomationReady`는 화면과 입력을 실제로 확인한 뒤에만 보고한다.
- 창(Viewer)의 수명은 VM·세션과 분리되어 있다. 창을 닫거나 다시 열어도 VM과 자동화는 그대로다.

## 기록

작업 환경 위치(root, 기본은 묶음의 `wintainer.json`)에 broker가 기록을 남긴다.

| 위치 | 내용 |
|---|---|
| `root\workspaces\<id>\` | VM 기록(JSON), 캡처, 연결 기록(`egress.jsonl`) |
| `root\images\<image key>\` | 이미지(레이어) 준비 기록과 캐시 |
| `root.launcher\` | 실행기 기록(마지막 VM, 디스크 정책, 시험 동의 등) |

- broker만 기록을 쓴다. 임시 파일에 쓰고 flush한 뒤 교체한다.
- 자원을 만들기 전에 의도와 예정 ID를 먼저 기록하고, 만든 직후 실제 값을 기록한다.
- broker가 다시 시작되거나 PC가 재부팅되면 기록과 실제 자원을 대조한다(`reconcile`).

## broker

- 로컬 전용 named pipe로 요청을 받는다. 연결한 프로세스 토큰의 SID와 무결성 수준을 확인한다. 요청에 적힌 owner나 VM ID는 믿지 않는다.
- root 폴더의 소유자, 보호 ACL, 무결성 레이블을 확인한다. 파일 배타 잠금으로 같은 root에 broker가 둘 뜨지 않게 한다.
- VM마다 취소와 작업자를 따로 둔다. 다른 환경이나 프로세스 이름으로 일괄 정리하지 않는다.
- 조작 요청은 자기가 소유한 Running VM에만 보낸다.

## 실패와 정리

- 실패하면 자신이 만든 자원만 만든 순서의 반대로 해제한다. 플랫폼이 알아서 되돌린다고 가정하지 않는다.
- 해제가 불분명하면 자원을 남기고 `NeedsReconcile`로 기록한다. 다음 시작이나 `cleanup`이 대조한다.
- 레이어는 `cleanup -Execute`로만 지운다. 대상은 다른 빌드용 레이어와 같은 빌드의 옛 이미지다(`-All`이면 전부). 켜진 VM, 정리가 확인되지 않은 기록, 실행 중인 사용자 Sandbox가 있으면 거부한다. 지울 목록을 보여 준 뒤 사람의 확인을 받는다.

## 소스 지도

```text
src/native/
├── cli/main.cpp                 dbictl 명령 분기
├── common/                      실행 신원(관리자·High 확인), 플랫폼 공통
├── inspect/                     호스트 조회, 읽기 전용 질의 작업자
├── image/                       프로파일, 이미지 계획, 레시피, 레이어 준비, 검증
├── runtime/
│   ├── workspace*.cpp           broker, 기록, 조작, 공유, 보기, 정리
│   ├── cms_container.cpp        CmService VM 만들기·시작·끄기
│   ├── cms_lifetime.cpp         VM 수명과 정리 순서
│   ├── cms_storage.cpp          VM 쓰기 저장소
│   ├── egress_proxy.cpp         네트워크 허용 목록 프록시
│   ├── image_retire.cpp         레이어 지우기
│   └── sandbox_presence.cpp     사용자 Windows Sandbox 감지
└── orchestrator/                작업 계획 정책(호스트/샌드박스 분배)
```
