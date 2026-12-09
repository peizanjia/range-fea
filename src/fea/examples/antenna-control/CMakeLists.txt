set(antenna_dir examples/antenna-control)
install(FILES antenna.npz geometry.json default.json hammer-1Ns.json hammer-10Ns-40ms.json n5-ringdown.json
        hammer.csv README.md scope.png cold-impact.png n5-ringdown.png n5-ringdown-scope.png
        DESTINATION ${antenna_dir} COMPONENT Application)
if(WIN32)
    install(FILES Open-Antenna-Control.cmd DESTINATION ${antenna_dir} COMPONENT Application)
endif()
