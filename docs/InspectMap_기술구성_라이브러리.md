# InspectMap 기술 구성 및 라이브러리 사용 현황

이 문서는 1차 버전의 **구현 기술**을 설명한다. 작업 절차와 결과 해석은 `InspectMap_1차_버전_핵심정리.md`를 참조한다. 내용은 현재 `CMakeLists.txt`와 `core/`, `apps/`, `cli/` 소스를 기준으로 정리했다.

## 1. 한눈에 보는 구성

| 구분 | 실제 사용 기술 | 담당 역할 |
| --- | --- | --- |
| 주 개발 언어 | C++20 | 다섯 GUI 프로그램, 공통 엔진, CLI와 테스트 구현 |
| GUI와 공통 기능 | Qt 6 (Core, Gui, Widgets, Sql, OpenGLWidgets) | 화면, 파일·JSON·XML, 영상 표시, SQLite 접근, 2D 도면 및 문서 출력 |
| 영상 보정 | OpenCV C++ | 어안 카메라 K/D/P를 이용한 왜곡 보정과 JPEG 처리 |
| 3D 정합·표시 | VTK + Qt 연동 | OBJ 모델·LAS 점군의 3D 표시, 대응점 정합, ICP, 레이 교차 및 영상 텍스처 표시 |
| 데이터 저장 | SQLite (Qt `QSQLITE` 드라이버) | 프로젝트, 영상, 카메라 자세, 탐지 검토, 정합 및 투영 결과 저장 |
| 빌드·검증 | CMake, MSVC, CTest | Windows 실행 파일 구성, 의존성 배포, 자동 테스트 |

**중요한 구분:** 손상 픽셀을 3D 모델에 투영하고 부재를 찾는 주 계산은 `InspectionMapEngine`의 C++ 레이–삼각형 교차 코드이다. VTK는 정합과 3D 시각화에도 쓰이지만, 손상 투영의 유일한 계산 엔진은 아니다.

## 2. 개발 언어와 실행 환경

- `CMakeLists.txt`의 프로젝트 언어는 `CXX`, 표준은 **C++20**이다. 다섯 프로그램(`ProjectManager`, `DataConverter`, `RegistrationTool`, `AIDamageManager`, `InspectionMapEditor`)과 공통 라이브러리(`InspectCore`, `RegistrationEngine`, `InspectionMapEngine`)가 같은 C++ 프로젝트로 빌드된다.
- 현재 빌드 구성은 **Visual Studio 2022 / MSVC x64**, Qt **6.10.3**, OpenCV **4.6 계열**(`opencv_world460`), VTK **9.6 계열**을 사용한다. 이는 현재 로컬 CMake 캐시의 구성이지 다른 환경에서 반드시 동일한 패치 버전을 요구한다는 뜻은 아니다. CMake에는 Qt 6.10 이상이 명시되어 있다.
- SQL은 SQLite 스키마·조회에, JSON은 입력 메타데이터와 교환 파일에, XML은 모델 메타데이터 및 XLSX 구성에, HTML/CSS는 망도 출력에 사용한다. 이들은 별도의 애플리케이션 실행 언어가 아니다.
- 프로그램 내부에 Python 런타임이나 웹 서버가 필요하지 않다. 제공된 AI 탐지·LLM 판정 결과는 별도 처리 결과를 JSON으로 가져오는 방식이며, 이 저장소의 GUI가 AI 모델 학습·추론을 직접 수행하지 않는다.

## 3. 라이브러리별 사용 위치

### Qt 6

| Qt 구성요소 | 사용 위치 | 사용 방법 |
| --- | --- | --- |
| `Core`, `Gui` | 전체 프로그램과 공통 엔진 | `QFile`/`QDir` 파일 관리, `QJsonDocument` 파싱·출력, `QXmlStreamReader` 메타데이터 읽기, `QMatrix4x4`/`QQuaternion` 좌표 변환, `QImageReader` 영상·EXIF 처리 |
| `Widgets` | 다섯 GUI 프로그램 | 프로젝트 목록, 데이터 표, 손상 선택·검토, 정합 제어, 망도 작성 화면 구성 |
| `Sql` + `QSQLITE` | `core/project_store.cpp`, `core/conversion_core.cpp`, `core/damage_store.cpp`, `apps/inspection_map_workflow.cpp` 등 | `project.sqlite`의 스키마 생성, 트랜잭션, 조회 및 결과 기록. 사진과 LAS 본체는 DB BLOB이 아니라 경로로 연결 |
| `Gui`의 2D 그리기 | `apps/inspection_map_editor.cpp` | `QGraphicsScene`/`QPainter`로 망도와 손상 번호를 그림. `QPdfWriter`로 PDF 출력. HTML에는 `QImage`로 그린 망도를 PNG로 내장 |
| `OpenGLWidgets` | 3D 화면을 가진 프로그램 | Qt 창 안에 VTK의 `QVTKOpenGLNativeWidget`을 배치 |

### OpenCV

`core/image_correction.cpp`에서 카메라 프로필의 내부행렬 **K**, 왜곡계수 **D**, 보정 영상 투영행렬 **P**를 읽는다. `cv::fisheye::initUndistortRectifyMap`과 `cv::remap`으로 영상을 보정하고, `imdecode`/`imencode`로 JPEG를 처리한다. 보정본은 원본과 분리 저장하고 EXIF 방향 정보를 유지한다. OpenCV를 손상 AI 추론이나 점군 ICP 구현에 사용하지는 않는다.

### VTK

- `apps/registration_engine.cpp`: `vtkOBJReader`로 OBJ 모델을 읽고, `vtkLandmarkTransform`으로 수동 대응점의 RigidBody/Similarity 변환을 구한다. `vtkIterativeClosestPointTransform`으로 점군–모델 ICP를 계산하고 `vtkStaticCellLocator`로 표면 거리와 겹침률을 평가한다.
- `apps/registration_tool.cpp`, `apps/lidar_preview.cpp`: 점군과 모델 표면, 촬영 위치·프러스텀을 3D로 그리고 점·면을 선택한다. LAS 파일의 기본 읽기는 `apps/lidar_preview.cpp`의 자체 코드가 담당한다. VTK의 LAS 전용 리더를 호출하는 구조는 아니다.
- `apps/map_damage_3d_view.cpp`: 모델, 3D 손상선, 점군, 카메라 위치를 화면에 중첩한다. 보정 영상을 모델 표면에 텍스처로 표시하며, 전체 영상은 `원본 중첩` 또는 `표면별 선택` 방식으로 볼 수 있다. 여기서 화면용 교차 판정에 `vtkStaticCellLocator`를 사용한다.

### SQLite

SQLite는 파일형 프로젝트 DB이며 Qt의 `QSqlDatabase`와 `QSqlQuery`로 접근한다. 주요 기록은 프로젝트·점검 범위, 영상 원본/보정본 경로, 초기 및 모델 정합 후 카메라 자세, 탐지 객체와 영상별 검토 판정, 정합 변환, 3D 손상 투영 실행·항목이다. 정합이나 투영의 **계산 자체**를 SQLite가 수행하는 것은 아니다.

## 4. 프로그램별 기술 적용

| 프로그램 | 주요 소스 | 라이브러리를 어떻게 쓰는가 |
| --- | --- | --- |
| 프로젝트 관리자 | `apps/project_manager.cpp`, `core/project_store.cpp` | Qt Widgets로 작업 범위를 고르고, Qt SQL/SQLite로 프로젝트 스키마와 모듈 현황을 관리한다. |
| 데이터 변환기 | `apps/data_converter.cpp`, `core/input_adapters.cpp`, `core/conversion_core.cpp`, `core/image_correction.cpp` | Qt로 Elios 스냅샷 JSON·영상·LAS 참조를 수집하고 SQLite에 등록한다. OpenCV로 광각 영상 왜곡을 보정한다. VTK는 점군 미리보기에 사용한다. |
| 정합 작업기 | `apps/registration_tool.cpp`, `apps/registration_engine.cpp`, `apps/lidar_preview.cpp` | VTK로 점군·OBJ를 표시하고 수동 대응점 또는 ICP 정합을 계산한다. 확정 변환은 Qt SQL로 저장하고 초기 카메라 자세를 모델 좌표계로 변환한다. |
| AI 손상정보 관리자 | `apps/ai_damage_manager.cpp`, `core/damage_store.cpp` | Qt로 외부 탐지 JSON을 읽고 영상 위 선·영역을 표시한다. 사용자의 채택·제외·보류 및 영상별 검토 저장을 SQLite에 기록한다. 프로그램 안에서 AI 추론을 다시 실행하지 않는다. |
| 외관망도 작성기 | `apps/inspection_map_engine.cpp`, `apps/inspection_map_workflow.cpp`, `apps/inspection_map_editor.cpp`, `apps/map_damage_3d_view.cpp` | C++ 엔진이 영상 좌표의 시선과 모델 삼각형 교차로 손상을 3D에 놓고 부재·면을 찾는다. Qt로 2D 망도·물량표와 PDF/HTML/JSON/XLSX를 출력한다. VTK는 3D 검토 화면에 사용한다. |

## 5. 파일 형식과 출력 구현

| 형식 | 입력·출력 | 구현 방식 |
| --- | --- | --- |
| OBJ, `meta.gxxml` | 모델 입력 | 정합·3D 표시에는 VTK OBJ 리더를 사용한다. 손상 투영 엔진은 OBJ 면과 XML 변환을 자체 파싱한다. |
| LAS | 점군 입력 | `lidar_preview.cpp`에서 LAS 헤더·점 레코드를 읽어 미리보기·정합 입력으로 전달한다. |
| DXF (`map/`) | 2D 방향도 입력 | `inspection_map_engine.cpp`에서 필요한 ASCII DXF 엔티티를 자체 파싱한다. 모든 DXF 방언을 처리하는 범용 CAD 라이브러리는 아니다. |
| JPEG, 카메라 JSON | 영상·보정 입력 | Qt 영상/JSON API와 OpenCV 어안 보정으로 처리한다. 영상 파일은 디스크에, 경로와 메타데이터는 DB에 보관한다. |
| PDF | 부재 망도 출력 | Qt `QPdfWriter`와 `QPainter`로 망도·손상 번호·물량표를 작성한다. |
| HTML | 부재 망도 출력 | Qt에서 망도 PNG와 표를 포함한 독립 HTML 파일을 생성한다. 별도 브라우저 앱이나 JavaScript 프레임워크는 필요하지 않다. |
| XLSX | 손상 물량표 출력 | `inspection_map_editor.cpp`에서 SpreadsheetML과 ZIP 파일 구조를 직접 작성한다. Excel 설치나 별도 XLSX 라이브러리를 요구하지 않는다. |
| JSON | 3D 손상 출력 | Qt `QJsonDocument`로 검토·투영 결과를 모델 좌표계 JSON으로 내보낸다. 필드 정의는 `model_damage_json.html`을 참조한다. |

## 6. 빌드와 검증

`CMakeLists.txt`가 실행 파일별 연결 라이브러리를 정의한다. Qt는 `windeployqt`, OpenCV·VTK는 빌드 후 DLL 복사 명령으로 실행 파일 옆에 배포한다. `cli/`의 테스트 실행 파일은 프로젝트 저장, 데이터 변환, 정합 엔진·미리보기, 손상 저장·검토, 망도 엔진·워크플로·UI를 검증하며 `CTest`에서 실행할 수 있다.

이 문서는 **실제 코드에서 확인한 직접 사용처**를 중심으로 작성했다. 외부 AI 모델의 학습 프레임워크, 추론 서버 및 사용된 모델 종류는 이 저장소의 CMake 의존성에 포함되지 않으므로 여기의 프로그램 라이브러리 목록에 넣지 않았다.
