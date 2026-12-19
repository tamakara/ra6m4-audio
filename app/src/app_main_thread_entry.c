#include "app_main_thread.h"
#include "app/app_main.h"

/* App Main Thread entry function */
/* pvParameters contains TaskHandle_t */
void app_main_thread_entry(void * pvParameters)
{
    FSP_PARAMETER_NOT_USED(pvParameters);

    app_main_run();
}
