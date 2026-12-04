/*
* Copyright (C) 2011-2014 MediaTek Inc.
*
* This program is free software: you can redistribute it and/or modify it under the terms of the
* GNU General Public License version 2 as published by the Free Software Foundation.
*
* This program is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
* without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
* See the GNU General Public License for more details.
*
* You should have received a copy of the GNU General Public License along with this program.
* If not, see <http://www.gnu.org/licenses/>.
*/

#ifdef DFT_TAG
#undef DFT_TAG
#endif
#define DFT_TAG         "[WCN-MOD-INIT]"

#include "wmt_detect.h"
#include "conn_drv_init.h"
#include "common_drv_init.h"
#include "fm_drv_init.h"
#include "wlan_drv_init.h"
#include "bluetooth_drv_init.h"
#include "gps_drv_init.h"

#if (MTK_WCN_REMOVE_KO)
int do_connectivity_driver_init(int chip_id)
{
	int i_ret = 0;
	int tmp_ret = 0;
	static int init_before;

	/* To avoid invoking more than once.*/
	if (init_before)
		return 0;
	init_before = 1;

	tmp_ret = do_common_drv_init(chip_id);
	i_ret += tmp_ret;
	if (tmp_ret) {
		WMT_DETECT_PR_ERR("do common driver not ready, ret:%d\n abort!\n", tmp_ret);
		return i_ret;
	}

	/*
	 * [port 6.18] The return value of this function becomes the ioctl result, and a negative
	 * value is reported to userspace as an errno - so a failing optional driver turned a
	 * perfectly good module init into "COMBO_IOCTL_DO_MODULE_INIT: no such file or directory"
	 * even though /dev/stpwmt and /dev/wmtWifi had just been created.
	 *
	 * Only the common layer and WLAN are required for WiFi. Bluetooth, GPS and FM are built
	 * here but are not used by this port (no BT/GPS/FM hardware path is wired on the mainline
	 * side), so they are reported but no longer counted.
	 */
	tmp_ret = do_bluetooth_drv_init(chip_id);
	if (tmp_ret)
		WMT_DETECT_PR_WARN("bluetooth driver init failed, ret:%d (ignored)\n", tmp_ret);

	tmp_ret = do_gps_drv_init(chip_id);
	if (tmp_ret)
		WMT_DETECT_PR_WARN("gps driver init failed, ret:%d (ignored)\n", tmp_ret);

	tmp_ret = do_fm_drv_init(chip_id);
	if (tmp_ret)
		WMT_DETECT_PR_WARN("fm driver init failed, ret:%d (ignored)\n", tmp_ret);

	tmp_ret = do_wlan_drv_init(chip_id);
	if (tmp_ret) {
		WMT_DETECT_PR_ERR("wlan driver init failed, ret:%d\n", tmp_ret);
		i_ret += tmp_ret;
	}

	return i_ret;
}
#endif

