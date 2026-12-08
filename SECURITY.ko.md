[English](SECURITY.md) | 한국어

# 보안 정책

## 지원 범위

Wintainer는 시험 단계다. 보안 수정은 `main` 브랜치의 최신 코드에만 한다.

## 취약점 알리기

**공개 이슈로 올리지 마세요.** GitHub 저장소의 **Security → Report a vulnerability**(비공개 보안 권고)로 알려 주세요. 이 기능을 쓸 수 없으면 저장소 관리자에게 비공개로 연락해 주세요.

다음을 적어 주면 도움이 된다.

- 영향: 무엇이 가능해지는가(예: VM 안 프로그램이 호스트 파일을 읽는다)
- 재현 조건: Windows 빌드, Wintainer 묶음의 `manifest.json` 빌드 정보, 명령
- 재현 단계(작동하는 공격 코드는 꼭 필요할 때만, 최소한으로)

받은 뒤 확인하고, 고칠 범위와 일정을 알려 준다.

## 범위에 드는 것

- VM 안 코드가 호스트 파일, 프로세스, 네트워크에 허용 범위를 넘어 닿는 경우
- 읽기 전용 공유를 VM이 고칠 수 있는 경우
- 네트워크를 끈 VM이 밖으로 통신하거나, 프록시 허용 목록 밖으로 나가는 경우
- broker named pipe를 다른 사용자나 낮은 무결성 프로세스가 쓸 수 있는 경우
- MCP 서버가 허용한 폴더(`-AllowHostPath`) 밖의 호스트 경로를 읽거나 쓰는 경우
- 정리 과정이 Wintainer가 만들지 않은 자원(사용자 Sandbox, 다른 VM, 레이어)을 지우는 경우
- 기록이나 로그에 자격 증명이 남는 경우

## 범위 밖

- Windows, Hyper-V, Windows Sandbox 자체의 취약점. Microsoft Security Response Center(MSRC)에 알려 주세요.
- 관리자 권한을 이미 가진 공격자가 호스트에서 할 수 있는 일
- `:rw`로 공유한 폴더에 VM이 쓴 파일(설계상 허용)
- 커널 디버거를 켠 VM이 있는 동안의 호스트 값 변경([커널 디버거](docs/kernel-debugging.md#호스트-영향)에 문서화됨)
