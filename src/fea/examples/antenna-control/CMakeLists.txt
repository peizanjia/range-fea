set(antenna_dir examples/antenna-control)
install(FILES antenna.npz geometry.json default.json hammer.csv README.md scope.png
        DESTINATION ${antenna_dir} COMPONENT Application)
if(WIN32)
    install(FILES Open-Antenna-Control.cmd DESTINATION ${antenna_dir} COMPONENT Application)
endif()
