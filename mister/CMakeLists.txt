#the mister launcher (Scripts/nullGC.sh , python 3.9 , stdlib) : its unittests on the host's python
if(Python3_FOUND)
	add_test(NAME mister_launcher COMMAND ${Python3_EXECUTABLE} -I -B -m unittest discover -s ${CMAKE_CURRENT_SOURCE_DIR}/tests)
	add_test(NAME mister_launcher_compile COMMAND ${Python3_EXECUTABLE} -I -B -c
		"import sys; compile(open(sys.argv[1]).read(), sys.argv[1], 'exec')" ${CMAKE_CURRENT_SOURCE_DIR}/Scripts/nullGC.sh)
	set_tests_properties(mister_launcher mister_launcher_compile PROPERTIES LABELS unit TIMEOUT 120)
endif()
