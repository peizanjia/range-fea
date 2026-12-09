set(demo_dir "examples/coursework-141")
install(FILES
    models/00-baseline-frame.rbm
    models/01-frame-141.rbm
    models/02-assign-conditions.rbm
    models/03-adaptive-plate.rbm
    models/04-native-sketch-seed-A.rbm
    models/05-adaptive-plate-solved.rbm
    models/06-fine-baseline.rbm
    models/07-fine-opened.rbm
    models/08-gmsh-adaptive-seed-A.rbm
    models/09-fine-opened-solved.rbm
    DESTINATION ${demo_dir}/models COMPONENT Application)
install(FILES adaptive/l-base.rbm adaptive/l-adaptive-2.rbm
    DESTINATION ${demo_dir}/adaptive COMPONENT Application)
install(FILES
    piezo/cantilever-none.rbm piezo/cantilever-LQR.rbm piezo/cantilever-MPC.rbm
    piezo/cantilever-none.csv piezo/cantilever-LQR.csv piezo/cantilever-MPC.csv
    DESTINATION ${demo_dir}/piezo COMPONENT Application)
install(FILES materials/caa3b2d8-a9d4-4bcf-9e2d-897123ecc156.json
    DESTINATION materials COMPONENT Application)
install(FILES README.md supports-gravity.png
    "${CMAKE_SOURCE_DIR}/../docs/rounds/2026-12-08-coursework-interface/beamer/course-report.pdf"
    DESTINATION ${demo_dir} COMPONENT Application)
