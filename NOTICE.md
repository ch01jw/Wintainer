# 고지

## 라이선스

Wintainer 자체의 코드는 Apache License 2.0을 따른다(2026-12-08에 정했다). 원문은 [LICENSE](LICENSE)에 있고, 저작권 표시와 다른 라이선스를 따르는 부분의 짧은 고지는 [NOTICE](NOTICE)에 있다. 이 문서는 그 고지를 풀어 쓴 것이다.

아래의 외부 구성요소(MIT)와 Microsoft 예제를 고쳐 만든 드라이버 파일(MS-PL)은 각자의 라이선스를 그대로 따른다. Apache License 2.0은 Wintainer의 코드에만 적용되고, Windows나 아래 "상표"의 이름에 대한 권리를 주지 않는다.

## 외부 구성요소

| 구성요소 | 버전 | 라이선스 | 쓰는 방식 |
|---|---|---|---|
| [nlohmann/json](https://github.com/nlohmann/json) | 3.12.0 | MIT | 빌드할 때 `tmp/deps/`로 받아 SHA-256(`aaf127c0…de63`)을 확인한다. 저장소에 넣지 않는다. 헤더 전용이라 빌드 결과물에 컴파일되어 들어간다 |

빌드 결과물에는 nlohmann/json이 컴파일되어 들어가므로, 묶음을 만드는 스크립트(`scripts/package-wintainer.ps1`)가 그 MIT 라이선스 문구와 아래 드라이버의 MS-PL 고지를 묶음의 `THIRD-PARTY-NOTICES.txt`에 넣는다. MIT 문구 원문은 [third_party/licenses/nlohmann-json-MIT.txt](third_party/licenses/nlohmann-json-MIT.txt)이고, 출처와 고정 해시는 [third_party/README.md](third_party/README.md)에 있다.

## Windows 구성요소

- 이 저장소와 빌드 결과물에는 Windows 바이너리가 들어 있지 않다.
- Wintainer는 실행하는 PC에 이미 설치된 Windows의 파일과 기능(Windows Sandbox 플랫폼, Hyper-V, servicing stack)을 그 PC 안에서 사용한다. VM의 레이어는 그 PC의 Windows 파일로 그 PC에서 만든다.
- `--app notepad`는 실행하는 PC의 메모장을 그때 VM으로 복사하고, VM을 끄면 복사본을 지운다.

## 상표

Microsoft, Windows, Windows Sandbox, Hyper-V는 Microsoft 그룹의 상표다. Docker는 Docker, Inc.의 상표다. 이 프로젝트는 Microsoft나 Docker, Inc.와 관계가 없고, 두 회사가 후원하거나 보증하지 않는다. 문서에서 Docker를 드는 것은 명령줄이 그와 비슷하다는 설명일 뿐이며, Docker 소프트웨어를 포함하거나 사용하지 않는다.

## 다른 사람이 만든 부분

- `src/guest/WintainerDisplay/driver.cpp`는 Microsoft의 IddSampleDriver를 고쳐 만들었고 MS-PL을 따른다(같은 폴더의 `LICENSE-MSPL.txt`).
- broker 실행 문맥 수정(`src/native/runtime/broker_launch.cpp`·`.hpp`, `tests/native/broker_launch_tests.cpp`, `tests/launcher/broker-launch-failure-offline-tests.ps1`, `schemas/broker-context.schema.json`, `schemas/broker-launch-report.schema.json`, `docs/broker-launch-context.md`)은 이 프로젝트가 갈라져 나온 팀 프로젝트의 동료가 만들었다. 만든 사람의 동의를 받아 이 저장소에 넣었다(2026-12-03).

## 비공개 인터페이스

Wintainer는 Windows Sandbox 플랫폼의 문서화되지 않은 인터페이스(`cmclient.dll`의 `Cms*` 함수 등)를 호출한다. 호환되게 호출하려고 일부 소스에 분석으로 복구한 인터페이스 정의와 구조체 배치가 들어 있다. 예:

- `src/native/runtime/cms_container.cpp`, `cms_storage.cpp`, `layer_handle.cpp`: CmService 호출 서명과 구조체
- `src/lab/WsbShim/wsb.idl`: `WindowsSandboxClient.exe`가 요구하는 RPC 인터페이스

이 인터페이스는 예고 없이 바뀔 수 있다. 바뀌었을 때의 동작은 [플랫폼 지원](docs/platform-support.md)에 있다. 이 저장소를 공개하거나 제품으로 배포하기 전에는 Windows 라이선스 조건과 분석·상호 운용 관련 법률을 따로 검토한다.
