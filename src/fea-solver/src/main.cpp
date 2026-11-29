#include <QLocale>
#include <cstdio>
#include <cstring>

#include <rbl_arguments_parser.h>
#include <rbl_logger.h>

#include "application.h"

int main(int argc, char *argv[])
{
    // Handle discovery before constructing Application or parsing a model.
    if (argc == 2 && std::strcmp(argv[1], "--task-transport-capabilities") == 0)
    {
#ifdef Q_OS_LINUX
        std::fputs("range-task-transport:abstract-v1\n", stdout);
#else
        std::fputs("range-task-transport:filesystem-v1\n", stdout);
#endif
        return 0;
    }

    RArgumentsParser::printHeader("Solver");

    QLocale::setDefault(QLocale::c());

    int exitValue = 0;
    if ((exitValue = Application(argc, argv).exec()) != 0)
    {
        RLogger::info("Application has terminated with error code (%d).\n", exitValue);
    }

    RArgumentsParser::printFooter();
    return exitValue;
} /* main */
