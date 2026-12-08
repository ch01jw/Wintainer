# broker 실행 문맥

관련 이슈: #2. Windows 11 26200.9711의 실제 PC에서 조사했다.

## 관측한 실패

패키지 앱에서 시작한 도구 계통에서는 관리자 High 프로세스의 `NtLoadKey2`가
`STATUS_INVALID_PARAMETER`로 실패했다. 같은 사용자, 같은 하이브, 같은 진단 코드로
Explorer에서 시작하면 로드와 해제가 성공했고, 같은 기존 제품 바이너리도 nucleus를
통과했다. Windows Sandbox가 꺼진 상태에서도 이전 경로의 실패는 재현됐다.

실패 ETW는 가상 레지스트리 콜백의 placeholder `NtCreateKey`에서 바깥 하이브 로드로
오류가 전파됨을 보였다. HKLM 바로 아래의 일반 키 생성은 정상 Explorer 문맥에서도
`C000000D`로 실패했고, SOFTWARE 아래의 일반 키 생성은 성공했다. 따라서 부모 키 위치
대조만으로 패키지 문맥을 검출해서는 안 된다. 하이브 로드와 일반 키 생성은 다른 작업이다.

상위 client silo의 정확한 ID와 커널 내부 최초 거부 분기의 실행 시 변수는 아직 관측하지
못했다. 모든 Job이 레지스트리 가상화를 한다거나 Job 자체가 하이브 로드를 금지한다고
단정하지 않는다. 기존 `TokenVirtualizationEnabled=0`, 패키지 ID 없음, `ServerSiloId=0`
관측도 상위 가상 레지스트리 문맥 전체가 없다는 증거가 아니다.

## 시작 경계

기존 `DETACHED_PROCESS | CREATE_NEW_PROCESS_GROUP`는 콘솔/신호 그룹만 분리한다.
새 broker 생성 시 호출자가 Job 안에 있으면 `PROC_THREAD_ATTRIBUTE_PARENT_PROCESS`로
같은 세션·같은 사용자의 실제 Windows Explorer를 지정한다. Explorer의 실행 파일 경로와
Job 미소속을 검증한 뒤, `CreateProcessAsUserW`에는 **호출자 자신의 primary token**을
명시한다. 다른 사용자의 토큰, Explorer의 토큰, SYSTEM 토큰을 빌리지 않는다.

생성된 자식은 suspended 상태에서 사용자·승격·Job 상태를 확인한 뒤에만 재개한다.
자식도 High 관리자·스레드 토큰 부재·Job 미소속을 검사한 다음 broker를 연다. 원래부터
Job 밖의 호출자는 기존 직접 생성 경로를 사용하며 동일한 자식 검증을 받는다.

클라이언트는 인증된 named pipe에서 실제 서버의 사용자·High 권한·바이너리 SHA-256·Job
미소속을 확인한 뒤 VM 요청을 보낸다. 프로세스 생성이나 시작 보고서의 `ok`는 VM READY가
아니다. `workspace broker-context --root <절대 경로>`는 이미 실행 중인 broker를 읽기만 한다.

`workspace serve --root ...` 직접 실행에도 같은 경계를 적용한다. `--native-context`와
`--launch-report`는 생성한 자식의 검사와 오류 전달을 위한 내부 옵션이며 검사를 생략하지 않는다.
시작 보고서는 root 부모의 새 `broker-launch-<GUID>.json`에 보존한다.

기존 broker를 강제 종료하거나 기존 VM을 옮기지 않는다. 다른 빌드의 broker를 쓰는 root는
기존 버전 불일치 규칙을 유지한다. 실패·거절·불확실한 시작을 다른 경로로 자동 재시도하지 않는다.
직접 생성한 suspended 자식이 검사에 실패하면 그 핸들로만 종료·회수를 확인한다.

## 범위와 한계

- PowerShell/cmd/GUI/패키지 앱 계통에서 사용하는 workspace broker 시작 경계를 수정했다.
- 관리자 권한, 동일 사용자의 일반 Explorer 데스크톱, Windows 플랫폼 기능은 여전히 필요하다.
  다른 사용자 Explorer, Job 안의 대체 셸, 접근 거절은 명시적으로 실패한다. 무인 서비스·SSH 등
  일반 Explorer가 없는 문맥까지 지원한다고 주장하지 않는다.
- `image build` 같은 실험용 저수준 직접 명령은 이번 자동 broker 생성 경계의 대상이 아니다.
- 일반 테스트는 VM 백엔드를 대체하거나 실행하지 않는다. 실제 VM 결과는 별도 기록한다.
- 전체 바탕화면 동시 로그온 및 SCRP 혼합 세션 문제의 해결 여부와는 별개다.

## 검증

`broker_launch_context_contract`는 Windows 명령줄의 한글·공백·후행 역슬래시 전달,
상대 경로 거절, 실제 인증 IPC의 문맥 응답, 다른 빌드 거절, VM 작업 미실행을 확인한다.
실제 실행 결과와 빌드 해시는 아래 기록을 따른다.

`broker-launch-failure-offline-tests`는 실제 PowerShell 실행기 함수를 가져와 실행 파일
경계만 대체한다. 문맥 조회 실패·시작 실패·handshake 실패·정리 불확실·사용자 불일치·
데스크톱 부재를 각각 한 번 반환하며, 실행기가 종료나 재시도를 하지 않는지 확인한다.

재현할 때는 다른 VM이 쓰는 실행 파일을 덮어쓰지 않는 별도 체크아웃/빌드 폴더를 사용한다.
관리자 PowerShell 또는 cmd에서 묶음의 `wintainer run --program cmd.exe --name context-check`를
실행한다. 패키지 앱에서 시작한 관리자 셸에서도 같은 명령을 사용한다. 별도의 Explorer
수동 실행은 필요하지 않다. root는 기존 VM의 root와 구분하고, 성공은 Guest 응답·실제 창
캡처로 확인한다. `workspace broker-context --root <root>`의 SHA-256이 실행한 파일과
같고 `in_job=false`, `integrity_rid=12288`인지 함께 기록한다.

2026-11-07 검증: `/W4 /WX` 빌드 통과. 실제 PC에서 기존 VM을 보존하며 CTest 39개와
추가 실행기 실패 시험 1개가 통과했다. 전체 등록 시험 중 `owned_workspace_and_real_ipc`
1개는 기존 VM의 뷰어와 충돌하는 것으로 문서화돼 있어 실행하지 않았다. 이 시험들을 실제
VM 부팅 검증으로 계상하지 않는다. Explorer에서 시작한 관리자 PowerShell → cmd 경로의
새 broker 생성·인증 조회·빈 시험 broker 정리도 통과했다(VM 생성 없음).

### 실제 VM 결과 (2026-11-07, 21:16~21:24 KST)

- 소스 기준: `c83f12187dbea68b90960a385a1ceb9607a43d11`에 이 수정 적용.
- 실제 dbictl SHA-256: `37a3e97f21571dd07fd61295ab419a0a74145dc9a489f475b9e2923fd8cf1e4d`.
- MSVC 14.51.36231, Debug /MTd. 기존 VM이 사용하는 실행 파일을 덮어쓰지 않는 별도 빌드·묶음.
- 호출자는 기존 실패 조건인 Job 소속 High 프로세스였다. 새 broker PID 2436은 동일 사용자,
  High(12288), `in_job=false`, 실제 바이너리 해시 일치를 응답했다.
- nucleus `0x00000000` (21:17:45 KST), 패키지 설치·보정·저장 성공. 공식 qualify는 실제 Guest
  부팅·에이전트 연결·GuiProbe 캡처·검증 VM 정리를 수행해 21:23:10에 `passed`를 기록했다.
- 그 뒤 다시 만든 작업 VM `f53c1d61-9d04-44bf-954c-85048a186b74`, container
  `97775a84-7fa1-44d2-a655-226eb48cd3b4`가 Running, bootstrap done, cmd.exe PID 4640으로
  실행됐다. 별도 읽기 전용 Guest 조회와 640×480 실제 창 PNG를 확인했다.
- 기존 VM의 container `bff2e8fa-8a8a-4d60-bfdd-56757c57cf6d`, cmd PID 4700,
  HWND 262198이 유지됐고 Guest 응답·창 캡처가 성공했다. 두 VM은 켜 두었으며 입력은 보내지 않았다.
- 앱 창 모드 검증이다. 전체 바탕화면 입력, 여러 VM 입력 격리, SCRP 연결, WSB와의 동시 동작을
  이 결과로 통과 처리하지 않는다. Windows Sandbox는 사용자 요청으로 종료돼 있었다.

실패 시의 정확한 커널 최초 분기까지 관측한 것은 아니다. 다만 원래의 사용자 토큰과 호출
계통을 유지하고 broker의 상속 문맥을 분리하는 변경으로 실제 이미지 준비와 VM 실행이
회복되는 것은 확인했다. 코드에 Job 설정 제거, 권한 검사 제거, Windows 수정은 없다.

## Windows 문서

- [프로세스 속성과 부모 지정](https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-updateprocthreadattribute)
- [CreateProcessAsUserW의 primary token](https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-createprocessasuserw)
- [일반 키 생성의 HKLM/HKU 바로 아래 제한](https://learn.microsoft.com/en-us/windows/win32/api/winreg/nf-winreg-regcreatekeya)
- [하이브 로드](https://learn.microsoft.com/en-us/windows/win32/api/winreg/nf-winreg-regloadkeyw)
