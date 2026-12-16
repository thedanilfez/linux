// SPDX-License-Identifier: GPL-2.0-only
/*
 * Lion Semiconductor LN8000 switched-capacitor battery charger driver.
 */

#include <linux/bitfield.h>
#include <linux/bits.h>
#include <linux/delay.h>
#include <linux/devm-helpers.h>
#include <linux/err.h>
#include <linux/i2c.h>
#include <linux/interrupt.h>
#include <linux/kernel.h>
#include <linux/minmax.h>
#include <linux/mod_devicetable.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/pm.h>
#include <linux/power_supply.h>
#include <linux/property.h>
#include <linux/regmap.h>
#include <linux/workqueue.h>

#define LN8000_REG_DEVICE_ID		0x00
#define LN8000_REG_INT1			0x01
#define LN8000_REG_INT1_MSK		0x02
#define LN8000_REG_SYS_STS		0x03
#define LN8000_REG_SAFETY_STS		0x04
#define LN8000_REG_FAULT1_STS		0x05
#define LN8000_REG_FAULT2_STS		0x06
#define LN8000_REG_ADC01_STS		0x09
#define LN8000_REG_ADC02_STS		0x0a
#define LN8000_REG_ADC03_STS		0x0b
#define LN8000_REG_ADC04_STS		0x0c
#define LN8000_REG_ADC06_STS		0x0e
#define LN8000_REG_ADC07_STS		0x0f
#define LN8000_REG_ADC08_STS		0x10
#define LN8000_REG_ADC09_STS		0x11
#define LN8000_REG_IIN_CTRL		0x1b
#define LN8000_REG_REGULATION_CTRL	0x1c
#define LN8000_REG_SYS_CTRL		0x1e
#define LN8000_REG_GLITCH_CTRL		0x20
#define LN8000_REG_FAULT_CTRL		0x21
#define LN8000_REG_NTC_CTRL		0x22
#define LN8000_REG_ADC_CTRL		0x23
#define LN8000_REG_ADC_CFG		0x24
#define LN8000_REG_RECOVERY_CTRL	0x25
#define LN8000_REG_TIMER_CTRL		0x26
#define LN8000_REG_THRESHOLD_CTRL	0x27
#define LN8000_REG_V_FLOAT_CTRL		0x28
#define LN8000_REG_CHARGE_CTRL		0x29
#define LN8000_REG_LION_CTRL		0x30
#define LN8000_REG_BC_OP_2		0x42
#define LN8000_REG_BC_STS_E		0x4d

#define LN8000_DEVICE_ID		0x42

#define LN8000_INT1_FAULT		BIT(7)
#define LN8000_INT1_NTC_PROT		BIT(6)
#define LN8000_INT1_CHARGE_PHASE	BIT(5)
#define LN8000_INT1_MODE		BIT(4)
#define LN8000_INT1_REV_CURR		BIT(3)
#define LN8000_INT1_TEMP		BIT(2)
#define LN8000_INT1_ADC_DONE		BIT(1)
#define LN8000_INT1_TIMER		BIT(0)

#define LN8000_SYS_STS_BYPASS_EN	BIT(3)
#define LN8000_SYS_STS_SWITCHING_EN	BIT(2)
#define LN8000_SYS_STS_STANDBY		BIT(1)
#define LN8000_SYS_STS_SHUTDOWN		BIT(0)

#define LN8000_SAFETY_TEMP_MAX		BIT(6)
#define LN8000_SAFETY_TEMP_REG		BIT(5)
#define LN8000_SAFETY_NTC_ALARM		BIT(4)
#define LN8000_SAFETY_NTC_SHUTDOWN	BIT(3)
#define LN8000_SAFETY_REV_IIN		BIT(2)

#define LN8000_FAULT1_WDT		BIT(7)
#define LN8000_FAULT1_VBAT_OV		BIT(6)
#define LN8000_FAULT1_VAC_UNPLUG	BIT(4)
#define LN8000_FAULT1_VAC_OV		BIT(3)
#define LN8000_FAULT1_VIN_OV		BIT(1)
#define LN8000_FAULT1_VFAULTS_MASK	GENMASK(6, 0)

#define LN8000_FAULT2_IIN_OC		BIT(7)
#define LN8000_FAULT2_VFAULT_LATCH	BIT(5)

#define LN8000_IIN_CFG_MASK		GENMASK(6, 0)
#define LN8000_IIN_CFG_MIN_UA		500000
#define LN8000_IIN_CFG_MAX_UA		6350000
#define LN8000_IIN_CFG_STEP_UA		50000
#define LN8000_IIN_OCP_OFFSET_UA	700000
#define LN8000_IIN_OCP_DEFAULT_UA	4000000

#define LN8000_REG_VFLOAT_LOOP_INT_EN	BIT(7)
#define LN8000_REG_IIN_LOOP_INT_EN	BIT(6)
#define LN8000_REG_VFLOAT_LOOP_DIS	BIT(5)
#define LN8000_REG_IIN_LOOP_DIS		BIT(4)
#define LN8000_REG_TEMP_MAX_EN		BIT(2)
#define LN8000_REG_TEMP_REG_EN		BIT(1)

#define LN8000_SYS_STANDBY_EN		BIT(3)
#define LN8000_SYS_REV_IIN_DET		BIT(2)
#define LN8000_SYS_EN_1TO1		BIT(0)

#define LN8000_GLITCH_VAC_OV_MASK	GENMASK(3, 2)
#define LN8000_VAC_OVP_DEFAULT_UV	12000000

#define LN8000_FAULT_DIS_MASK		GENMASK(6, 2)

#define LN8000_ADC_MODE_MASK		GENMASK(7, 5)
#define LN8000_ADC_MODE_AUTO_HIB	0
#define LN8000_ADC_MODE_SHUTDOWN	2
#define LN8000_ADC_HIB_DELAY_MASK	GENMASK(4, 3)
#define LN8000_ADC_HIB_DELAY_4S		3
#define LN8000_ADC_NTC_MSB_MASK		GENMASK(1, 0)
#define LN8000_NTC_ALARM_DEFAULT	226

#define LN8000_ADC_CFG_BASE		0x3f
#define LN8000_ADC_CFG_TSBAT		BIT(6)
#define LN8000_ADC_CFG_TSBUS		BIT(7)

#define LN8000_REC_AUTO_MASK		GENMASK(7, 4)
#define LN8000_REC_TBUS_MON_EN		BIT(1)
#define LN8000_REC_TBAT_MON_EN		BIT(0)

#define LN8000_TIMER_WDT_EN		BIT(7)
#define LN8000_TIMER_CLEAR_VFAULT	BIT(2)
#define LN8000_TIMER_PAUSE_ADC		BIT(1)
#define LN8000_TIMER_PAUSE_INT		BIT(0)

#define LN8000_THRESHOLD_CTRL_INIT	0x0e

#define LN8000_VFLOAT_MIN_UV		3725000
#define LN8000_VFLOAT_MAX_UV		5000000
#define LN8000_VFLOAT_STEP_UV		5000
#define LN8000_VFLOAT_DEFAULT_UV	4400000

#define LN8000_CHARGE_SW_INIT		BIT(7)
#define LN8000_LION_UNLOCK		0xc6
#define LN8000_BC_OP2_SOFT_RESET	BIT(0)

#define LN8000_RCP_ENABLE_IIN_UA	400000
#define LN8000_RCP_LOW_IIN_UA		70000
#define LN8000_RCP_LOW_HEADROOM_UV	100000
#define LN8000_MONITOR_START_MS		500
#define LN8000_MONITOR_INTERVAL_MS	1000

#define LN8000_ADC_IIN_STEP_UA		4890
#define LN8000_ADC_VAC_STEP_UV		16000
#define LN8000_ADC_VAC_OFFSET		5
#define LN8000_ADC_VIN_STEP_UV		16000
#define LN8000_ADC_VOUT_STEP_UV		5000
#define LN8000_ADC_VBAT_STEP_UV		5000
#define LN8000_ADC_DIETEMP_MIN_DC	(-250)
#define LN8000_ADC_DIETEMP_MAX_DC	1600

enum ln8000_adc_chan {
	LN8000_ADC_IIN,
	LN8000_ADC_VAC,
	LN8000_ADC_VIN,
	LN8000_ADC_VOUT,
	LN8000_ADC_VBAT,
	LN8000_ADC_DIETEMP,
};

struct ln8000_status {
	u8 sys;
	u8 safety;
	u8 fault1;
	u8 fault2;
};

struct ln8000_charger {
	struct device *dev;
	struct regmap *regmap;
	struct power_supply *psy;
	struct mutex lock; /* Serializes hardware access and state. */
	struct delayed_work monitor_work;
	unsigned int vac_ovp_uv;
	unsigned int iin_limit_ua;
	unsigned int vfloat_max_uv;
	unsigned int vfloat_uv;
	bool tbus_mon;
	bool tbat_mon;
	bool bypass_mode;
	bool charging_enabled;
	bool rcp_enabled;
};

static const unsigned int ln8000_vac_ovp_table[] = {
	6500000,
	11000000,
	12000000,
	13000000,
};

static const struct regmap_config ln8000_regmap_config = {
	.reg_bits = 8,
	.val_bits = 8,
	.max_register = LN8000_REG_BC_STS_E,
	.cache_type = REGCACHE_NONE,
};

static int ln8000_read_status_locked(struct ln8000_charger *ln,
				     struct ln8000_status *st)
{
	u8 buf[4];
	int ret;

	ret = regmap_bulk_read(ln->regmap, LN8000_REG_SYS_STS, buf, sizeof(buf));
	if (ret)
		return ret;

	st->sys = buf[0];
	st->safety = buf[1];
	st->fault1 = buf[2];
	st->fault2 = buf[3];
	return 0;
}

static int ln8000_read_int_locked(struct ln8000_charger *ln, unsigned int *val)
{
	int ret, resume_ret;

	/* Hardware requires pausing interrupt updates for 1 ms before reading. */
	ret = regmap_update_bits(ln->regmap, LN8000_REG_TIMER_CTRL,
				 LN8000_TIMER_PAUSE_INT, LN8000_TIMER_PAUSE_INT);
	if (ret)
		return ret;

	usleep_range(1000, 1100);

	ret = regmap_read(ln->regmap, LN8000_REG_INT1, val);
	resume_ret = regmap_update_bits(ln->regmap, LN8000_REG_TIMER_CTRL,
					LN8000_TIMER_PAUSE_INT, 0);
	return ret ?: resume_ret;
}

static int ln8000_clear_latched_vfault_locked(struct ln8000_charger *ln)
{
	int ret;

	ret = regmap_update_bits(ln->regmap, LN8000_REG_TIMER_CTRL,
				 LN8000_TIMER_CLEAR_VFAULT,
				 LN8000_TIMER_CLEAR_VFAULT);
	if (ret)
		return ret;

	usleep_range(1000, 1100);

	return regmap_update_bits(ln->regmap, LN8000_REG_TIMER_CTRL,
				  LN8000_TIMER_CLEAR_VFAULT, 0);
}

static int ln8000_read_adc_locked(struct ln8000_charger *ln,
				  enum ln8000_adc_chan chan, int *val)
{
	unsigned int reg;
	int raw, ret, resume_ret;
	u8 buf[2];

	switch (chan) {
	case LN8000_ADC_IIN:
		reg = LN8000_REG_ADC01_STS;
		break;
	case LN8000_ADC_VAC:
		reg = LN8000_REG_ADC02_STS;
		break;
	case LN8000_ADC_VIN:
		reg = LN8000_REG_ADC03_STS;
		break;
	case LN8000_ADC_VOUT:
		reg = LN8000_REG_ADC04_STS;
		break;
	case LN8000_ADC_VBAT:
		reg = LN8000_REG_ADC06_STS;
		break;
	case LN8000_ADC_DIETEMP:
		reg = LN8000_REG_ADC07_STS;
		break;
	default:
		return -EINVAL;
	}

	ret = regmap_update_bits(ln->regmap, LN8000_REG_TIMER_CTRL,
				 LN8000_TIMER_PAUSE_ADC, LN8000_TIMER_PAUSE_ADC);
	if (ret)
		return ret;

	ret = regmap_bulk_read(ln->regmap, reg, buf, sizeof(buf));
	resume_ret = regmap_update_bits(ln->regmap, LN8000_REG_TIMER_CTRL,
					LN8000_TIMER_PAUSE_ADC, 0);
	if (ret)
		return ret;
	if (resume_ret)
		return resume_ret;

	switch (chan) {
	case LN8000_ADC_IIN:
		raw = ((buf[1] & 0x03) << 8) | buf[0];
		*val = raw * LN8000_ADC_IIN_STEP_UA;
		break;
	case LN8000_ADC_VAC:
		raw = (((buf[1] & 0x0f) << 6) | ((buf[0] & 0xfc) >> 2)) +
		      LN8000_ADC_VAC_OFFSET;
		*val = raw * LN8000_ADC_VAC_STEP_UV;
		break;
	case LN8000_ADC_VIN:
		raw = ((buf[1] & 0x3f) << 4) | ((buf[0] & 0xf0) >> 4);
		*val = raw * LN8000_ADC_VIN_STEP_UV;
		break;
	case LN8000_ADC_VOUT:
		raw = (buf[1] << 2) | ((buf[0] & 0xc0) >> 6);
		*val = raw * LN8000_ADC_VOUT_STEP_UV;
		break;
	case LN8000_ADC_VBAT:
		raw = ((buf[1] & 0x03) << 8) | buf[0];
		*val = raw * LN8000_ADC_VBAT_STEP_UV;
		break;
	case LN8000_ADC_DIETEMP:
		raw = ((buf[1] & 0x0f) << 6) | ((buf[0] & 0xfc) >> 2);
		*val = clamp((935 - raw) * 4350 / 1000,
			     LN8000_ADC_DIETEMP_MIN_DC,
			     LN8000_ADC_DIETEMP_MAX_DC);
		break;
	}

	return 0;
}

static int ln8000_set_vac_ovp_locked(struct ln8000_charger *ln,
				     unsigned int uv)
{
	unsigned int i;
	int ret;

	for (i = 0; i < ARRAY_SIZE(ln8000_vac_ovp_table); i++) {
		if (ln8000_vac_ovp_table[i] == uv) {
			ret = regmap_update_bits(ln->regmap,
						 LN8000_REG_GLITCH_CTRL,
						 LN8000_GLITCH_VAC_OV_MASK,
						 FIELD_PREP(LN8000_GLITCH_VAC_OV_MASK, i));
			if (!ret)
				ln->vac_ovp_uv = uv;
			return ret;
		}
	}

	return -EINVAL;
}

static int ln8000_set_iin_limit_locked(struct ln8000_charger *ln,
				       unsigned int ua)
{
	unsigned int reg_val;
	int ret;

	if (ua < LN8000_IIN_CFG_MIN_UA || ua > LN8000_IIN_CFG_MAX_UA)
		return -EINVAL;

	reg_val = ua / LN8000_IIN_CFG_STEP_UA;
	ret = regmap_update_bits(ln->regmap, LN8000_REG_IIN_CTRL,
				 LN8000_IIN_CFG_MASK,
				 FIELD_PREP(LN8000_IIN_CFG_MASK, reg_val));
	if (!ret)
		ln->iin_limit_ua = reg_val * LN8000_IIN_CFG_STEP_UA;
	return ret;
}

static int ln8000_set_vfloat_locked(struct ln8000_charger *ln, unsigned int uv)
{
	unsigned int reg_val;
	int ret;

	if (uv < LN8000_VFLOAT_MIN_UV || uv > ln->vfloat_max_uv)
		return -EINVAL;

	reg_val = (uv - LN8000_VFLOAT_MIN_UV) / LN8000_VFLOAT_STEP_UV;
	ret = regmap_write(ln->regmap, LN8000_REG_V_FLOAT_CTRL, reg_val);
	if (!ret)
		ln->vfloat_uv = LN8000_VFLOAT_MIN_UV +
				reg_val * LN8000_VFLOAT_STEP_UV;
	return ret;
}

static int ln8000_enter_standby_locked(struct ln8000_charger *ln)
{
	int ret;

	ret = regmap_update_bits(ln->regmap, LN8000_REG_SYS_CTRL,
				 LN8000_SYS_STANDBY_EN | LN8000_SYS_REV_IIN_DET |
				 LN8000_SYS_EN_1TO1,
				 LN8000_SYS_STANDBY_EN);
	if (ret)
		return ret;

	ln->charging_enabled = false;
	ln->rcp_enabled = false;
	return 0;
}

static int ln8000_start_charging_locked(struct ln8000_charger *ln, bool bypass)
{
	struct ln8000_status st;
	unsigned int ctrl;
	int ret;

	ret = ln8000_read_status_locked(ln, &st);
	if (ret)
		return ret;

	if ((st.fault1 & LN8000_FAULT1_VFAULTS_MASK) ||
	    (st.safety & LN8000_SAFETY_TEMP_MAX))
		return -EIO;

	if ((ln->tbus_mon || ln->tbat_mon) &&
	    (st.safety & LN8000_SAFETY_NTC_SHUTDOWN))
		return -EIO;

	if (st.fault2 & LN8000_FAULT2_VFAULT_LATCH) {
		ret = ln8000_clear_latched_vfault_locked(ln);
		if (ret)
			return ret;
	}

	/* Keep reverse-current detection off until input current ramps up. */
	ctrl = bypass ? LN8000_SYS_EN_1TO1 : 0;
	ret = regmap_update_bits(ln->regmap, LN8000_REG_SYS_CTRL,
				 LN8000_SYS_STANDBY_EN | LN8000_SYS_REV_IIN_DET |
				 LN8000_SYS_EN_1TO1,
				 ctrl);
	if (ret)
		return ret;

	ln->bypass_mode = bypass;
	ln->charging_enabled = true;
	ln->rcp_enabled = false;
	mod_delayed_work(system_percpu_wq, &ln->monitor_work,
			 msecs_to_jiffies(LN8000_MONITOR_START_MS));
	return 0;
}

static void ln8000_monitor_work(struct work_struct *work)
{
	struct ln8000_charger *ln =
		container_of(work, struct ln8000_charger, monitor_work.work);
	struct ln8000_status st;
	int iin_ua, vin_uv, vbat_uv, headroom_uv, ret;
	bool notify = false;

	mutex_lock(&ln->lock);

	if (!ln->charging_enabled)
		goto unlock;

	ret = ln8000_read_status_locked(ln, &st);
	if (ret)
		goto reschedule;

	if (!(st.sys & (LN8000_SYS_STS_SWITCHING_EN | LN8000_SYS_STS_BYPASS_EN))) {
		/* Latch STANDBY_EN after hardware exits switching to stop auto-restart. */
		ln8000_enter_standby_locked(ln);
		notify = true;
		goto unlock;
	}

	if (!ln->rcp_enabled) {
		ret = ln8000_read_adc_locked(ln, LN8000_ADC_IIN, &iin_ua);
		if (ret)
			goto reschedule;

		if (iin_ua > LN8000_RCP_ENABLE_IIN_UA) {
			ret = regmap_update_bits(ln->regmap, LN8000_REG_SYS_CTRL,
						 LN8000_SYS_REV_IIN_DET,
						 LN8000_SYS_REV_IIN_DET);
			if (!ret)
				ln->rcp_enabled = true;
		} else if (iin_ua < LN8000_RCP_LOW_IIN_UA) {
			ret = ln8000_read_adc_locked(ln, LN8000_ADC_VIN, &vin_uv);
			if (ret)
				goto reschedule;
			ret = ln8000_read_adc_locked(ln, LN8000_ADC_VBAT, &vbat_uv);
			if (ret)
				goto reschedule;

			headroom_uv = vin_uv - (ln->bypass_mode ? vbat_uv : 2 * vbat_uv);
			if (headroom_uv < LN8000_RCP_LOW_HEADROOM_UV) {
				ln8000_enter_standby_locked(ln);
				notify = true;
				goto unlock;
			}
		}
	}

reschedule:
	schedule_delayed_work(&ln->monitor_work,
			      msecs_to_jiffies(LN8000_MONITOR_INTERVAL_MS));
unlock:
	mutex_unlock(&ln->lock);

	if (notify)
		power_supply_changed(ln->psy);
}

static irqreturn_t ln8000_irq_handler(int irq, void *data)
{
	struct ln8000_charger *ln = data;
	struct ln8000_status st;
	unsigned int int1;
	int ret;

	mutex_lock(&ln->lock);

	ret = ln8000_read_int_locked(ln, &int1);
	if (ret) {
		dev_err_ratelimited(ln->dev, "failed to read interrupt status: %d\n", ret);
		mutex_unlock(&ln->lock);
		return IRQ_NONE;
	}

	ret = ln8000_read_status_locked(ln, &st);
	if (ret) {
		mutex_unlock(&ln->lock);
		return IRQ_HANDLED;
	}

	if (st.fault2 & LN8000_FAULT2_VFAULT_LATCH)
		ln8000_clear_latched_vfault_locked(ln);

	if (st.fault1 & LN8000_FAULT1_VBAT_OV)
		dev_warn_ratelimited(ln->dev, "battery over-voltage fault\n");
	if (st.fault1 & (LN8000_FAULT1_VAC_OV | LN8000_FAULT1_VIN_OV))
		dev_warn_ratelimited(ln->dev, "input over-voltage fault\n");
	if (st.fault2 & LN8000_FAULT2_IIN_OC)
		dev_warn_ratelimited(ln->dev, "input over-current fault\n");
	if (st.safety & LN8000_SAFETY_TEMP_MAX)
		dev_warn_ratelimited(ln->dev, "die over-temperature shutdown\n");
	if ((ln->tbus_mon || ln->tbat_mon) &&
	    (st.safety & LN8000_SAFETY_NTC_SHUTDOWN))
		dev_warn_ratelimited(ln->dev, "NTC over-temperature shutdown\n");
	if (st.safety & LN8000_SAFETY_REV_IIN)
		dev_warn_ratelimited(ln->dev, "reverse input current fault\n");

	if (ln->charging_enabled &&
	    (st.sys & (LN8000_SYS_STS_STANDBY | LN8000_SYS_STS_SHUTDOWN)))
		ln8000_enter_standby_locked(ln);

	mutex_unlock(&ln->lock);

	power_supply_changed(ln->psy);
	return IRQ_HANDLED;
}

static int ln8000_get_health_locked(struct ln8000_charger *ln, int *val)
{
	struct ln8000_status st;
	int ret;

	ret = ln8000_read_status_locked(ln, &st);
	if (ret)
		return ret;

	if (st.safety & LN8000_SAFETY_TEMP_MAX)
		*val = POWER_SUPPLY_HEALTH_OVERHEAT;
	else if ((ln->tbus_mon || ln->tbat_mon) &&
		 (st.safety & LN8000_SAFETY_NTC_SHUTDOWN))
		*val = POWER_SUPPLY_HEALTH_OVERHEAT;
	else if (st.fault1 & (LN8000_FAULT1_VBAT_OV | LN8000_FAULT1_VAC_OV |
			      LN8000_FAULT1_VIN_OV))
		*val = POWER_SUPPLY_HEALTH_OVERVOLTAGE;
	else if (st.fault2 & LN8000_FAULT2_IIN_OC)
		*val = POWER_SUPPLY_HEALTH_OVERCURRENT;
	else if (st.fault1 & LN8000_FAULT1_WDT)
		*val = POWER_SUPPLY_HEALTH_WATCHDOG_TIMER_EXPIRE;
	else if (st.fault1 & LN8000_FAULT1_VAC_UNPLUG)
		*val = POWER_SUPPLY_HEALTH_UNDERVOLTAGE;
	else if ((st.safety & LN8000_SAFETY_TEMP_REG) ||
		 ((ln->tbus_mon || ln->tbat_mon) &&
		  (st.safety & LN8000_SAFETY_NTC_ALARM)))
		*val = POWER_SUPPLY_HEALTH_WARM;
	else
		*val = POWER_SUPPLY_HEALTH_GOOD;

	return 0;
}

static int ln8000_get_property(struct power_supply *psy,
			       enum power_supply_property psp,
			       union power_supply_propval *val)
{
	struct ln8000_charger *ln = power_supply_get_drvdata(psy);
	struct ln8000_status st;
	int ret = 0;

	switch (psp) {
	case POWER_SUPPLY_PROP_MODEL_NAME:
		val->strval = "LN8000";
		return 0;
	case POWER_SUPPLY_PROP_MANUFACTURER:
		val->strval = "Lion Semiconductor";
		return 0;
	case POWER_SUPPLY_PROP_SCOPE:
		val->intval = POWER_SUPPLY_SCOPE_DEVICE;
		return 0;
	default:
		break;
	}

	mutex_lock(&ln->lock);

	switch (psp) {
	case POWER_SUPPLY_PROP_STATUS:
		ret = ln8000_read_status_locked(ln, &st);
		if (ret)
			break;
		if (st.sys & (LN8000_SYS_STS_SWITCHING_EN |
			      LN8000_SYS_STS_BYPASS_EN))
			val->intval = POWER_SUPPLY_STATUS_CHARGING;
		else
			val->intval = POWER_SUPPLY_STATUS_NOT_CHARGING;
		break;
	case POWER_SUPPLY_PROP_ONLINE:
		ret = ln8000_read_status_locked(ln, &st);
		if (ret)
			break;
		val->intval = !!(st.sys & (LN8000_SYS_STS_SWITCHING_EN |
					   LN8000_SYS_STS_BYPASS_EN));
		break;
	case POWER_SUPPLY_PROP_PRESENT:
		ret = ln8000_read_status_locked(ln, &st);
		if (ret)
			break;
		val->intval = !(st.fault1 & LN8000_FAULT1_VAC_UNPLUG);
		break;
	case POWER_SUPPLY_PROP_HEALTH:
		ret = ln8000_get_health_locked(ln, &val->intval);
		break;
	case POWER_SUPPLY_PROP_CHARGE_TYPE:
		ret = ln8000_read_status_locked(ln, &st);
		if (ret)
			break;
		if (st.sys & LN8000_SYS_STS_BYPASS_EN)
			val->intval = POWER_SUPPLY_CHARGE_TYPE_BYPASS;
		else if (st.sys & LN8000_SYS_STS_SWITCHING_EN)
			val->intval = POWER_SUPPLY_CHARGE_TYPE_FAST;
		else
			val->intval = POWER_SUPPLY_CHARGE_TYPE_NONE;
		break;
	case POWER_SUPPLY_PROP_VOLTAGE_NOW:
		ret = ln8000_read_adc_locked(ln, LN8000_ADC_VIN, &val->intval);
		break;
	case POWER_SUPPLY_PROP_CURRENT_NOW:
		ret = ln8000_read_adc_locked(ln, LN8000_ADC_IIN, &val->intval);
		break;
	case POWER_SUPPLY_PROP_INPUT_VOLTAGE_LIMIT:
		val->intval = ln->vac_ovp_uv;
		break;
	case POWER_SUPPLY_PROP_INPUT_CURRENT_LIMIT:
		val->intval = ln->iin_limit_ua;
		break;
	case POWER_SUPPLY_PROP_CONSTANT_CHARGE_VOLTAGE:
		val->intval = ln->vfloat_uv;
		break;
	case POWER_SUPPLY_PROP_TEMP:
		ret = ln8000_read_adc_locked(ln, LN8000_ADC_DIETEMP, &val->intval);
		break;
	default:
		ret = -EINVAL;
		break;
	}

	mutex_unlock(&ln->lock);
	return ret;
}

static int ln8000_set_property(struct power_supply *psy,
			       enum power_supply_property psp,
			       const union power_supply_propval *val)
{
	struct ln8000_charger *ln = power_supply_get_drvdata(psy);
	int ret;

	mutex_lock(&ln->lock);

	switch (psp) {
	case POWER_SUPPLY_PROP_STATUS:
		switch (val->intval) {
		case POWER_SUPPLY_STATUS_CHARGING:
			ret = ln8000_start_charging_locked(ln, ln->bypass_mode);
			break;
		case POWER_SUPPLY_STATUS_UNKNOWN:
		case POWER_SUPPLY_STATUS_DISCHARGING:
		case POWER_SUPPLY_STATUS_NOT_CHARGING:
			ret = ln8000_enter_standby_locked(ln);
			break;
		default:
			ret = -EINVAL;
			break;
		}
		break;
	case POWER_SUPPLY_PROP_CHARGE_TYPE:
		switch (val->intval) {
		case POWER_SUPPLY_CHARGE_TYPE_NONE:
			ret = ln8000_enter_standby_locked(ln);
			break;
		case POWER_SUPPLY_CHARGE_TYPE_FAST: {
			bool was_charging = ln->charging_enabled;

			if (was_charging && ln->bypass_mode) {
				ret = ln8000_enter_standby_locked(ln);
				if (ret)
					break;
			}
			ln->bypass_mode = false;
			ret = was_charging ?
			      ln8000_start_charging_locked(ln, false) : 0;
			break;
		}
		case POWER_SUPPLY_CHARGE_TYPE_BYPASS: {
			bool was_charging = ln->charging_enabled;

			if (was_charging && !ln->bypass_mode) {
				ret = ln8000_enter_standby_locked(ln);
				if (ret)
					break;
			}
			ln->bypass_mode = true;
			ret = was_charging ?
			      ln8000_start_charging_locked(ln, true) : 0;
			break;
		}
		default:
			ret = -EINVAL;
			break;
		}
		break;
	case POWER_SUPPLY_PROP_INPUT_VOLTAGE_LIMIT:
		ret = ln8000_set_vac_ovp_locked(ln, val->intval);
		break;
	case POWER_SUPPLY_PROP_INPUT_CURRENT_LIMIT:
		ret = ln8000_set_iin_limit_locked(ln, val->intval);
		break;
	case POWER_SUPPLY_PROP_CONSTANT_CHARGE_VOLTAGE:
		ret = ln8000_set_vfloat_locked(ln, val->intval);
		break;
	default:
		ret = -EINVAL;
		break;
	}

	mutex_unlock(&ln->lock);

	if (!ret)
		power_supply_changed(ln->psy);

	return ret;
}

static int ln8000_property_is_writeable(struct power_supply *psy,
					enum power_supply_property psp)
{
	switch (psp) {
	case POWER_SUPPLY_PROP_STATUS:
	case POWER_SUPPLY_PROP_CHARGE_TYPE:
	case POWER_SUPPLY_PROP_INPUT_VOLTAGE_LIMIT:
	case POWER_SUPPLY_PROP_INPUT_CURRENT_LIMIT:
	case POWER_SUPPLY_PROP_CONSTANT_CHARGE_VOLTAGE:
		return 1;
	default:
		return 0;
	}
}

static const enum power_supply_property ln8000_properties[] = {
	POWER_SUPPLY_PROP_STATUS,
	POWER_SUPPLY_PROP_ONLINE,
	POWER_SUPPLY_PROP_PRESENT,
	POWER_SUPPLY_PROP_HEALTH,
	POWER_SUPPLY_PROP_CHARGE_TYPE,
	POWER_SUPPLY_PROP_VOLTAGE_NOW,
	POWER_SUPPLY_PROP_CURRENT_NOW,
	POWER_SUPPLY_PROP_INPUT_VOLTAGE_LIMIT,
	POWER_SUPPLY_PROP_INPUT_CURRENT_LIMIT,
	POWER_SUPPLY_PROP_CONSTANT_CHARGE_VOLTAGE,
	POWER_SUPPLY_PROP_TEMP,
	POWER_SUPPLY_PROP_SCOPE,
	POWER_SUPPLY_PROP_MODEL_NAME,
	POWER_SUPPLY_PROP_MANUFACTURER,
};

static const struct power_supply_desc ln8000_psy_desc = {
	.name = "ln8000-charger",
	.type = POWER_SUPPLY_TYPE_USB,
	.properties = ln8000_properties,
	.num_properties = ARRAY_SIZE(ln8000_properties),
	.get_property = ln8000_get_property,
	.set_property = ln8000_set_property,
	.property_is_writeable = ln8000_property_is_writeable,
};

static int ln8000_soft_reset(struct ln8000_charger *ln)
{
	int ret;

	ret = regmap_write(ln->regmap, LN8000_REG_LION_CTRL, LN8000_LION_UNLOCK);
	if (ret)
		return ret;

	ret = regmap_update_bits(ln->regmap, LN8000_REG_BC_OP_2,
				 LN8000_BC_OP2_SOFT_RESET,
				 LN8000_BC_OP2_SOFT_RESET);
	if (ret)
		return ret;

	usleep_range(10000, 11000);
	return 0;
}

static int ln8000_hw_init(struct ln8000_charger *ln)
{
	unsigned int reg_val;
	int ret;

	/* Mask all interrupts until hardware configuration is complete. */
	ret = regmap_write(ln->regmap, LN8000_REG_INT1_MSK, 0xff);
	if (ret)
		return ret;

	ret = ln8000_enter_standby_locked(ln);
	if (ret)
		return ret;

	ret = ln8000_set_vfloat_locked(ln, ln->vfloat_uv);
	if (ret)
		return ret;

	ret = ln8000_set_vac_ovp_locked(ln, ln->vac_ovp_uv);
	if (ret)
		return ret;

	ret = ln8000_set_iin_limit_locked(ln, ln->iin_limit_ua);
	if (ret)
		return ret;

	/* Keep all voltage and input over-current protections enabled. */
	ret = regmap_update_bits(ln->regmap, LN8000_REG_FAULT_CTRL,
				 LN8000_FAULT_DIS_MASK, 0);
	if (ret)
		return ret;

	/* Enable VFLOAT, IIN, and die thermal regulation and shutdown. */
	reg_val = LN8000_REG_VFLOAT_LOOP_INT_EN | LN8000_REG_IIN_LOOP_INT_EN |
		  LN8000_REG_TEMP_MAX_EN | LN8000_REG_TEMP_REG_EN;
	ret = regmap_update_bits(ln->regmap, LN8000_REG_REGULATION_CTRL,
				 reg_val | LN8000_REG_VFLOAT_LOOP_DIS |
				 LN8000_REG_IIN_LOOP_DIS,
				 reg_val);
	if (ret)
		return ret;

	/* Disable auto-recovery so faults stay latched in standby. */
	reg_val = (ln->tbus_mon ? LN8000_REC_TBUS_MON_EN : 0) |
		  (ln->tbat_mon ? LN8000_REC_TBAT_MON_EN : 0);
	ret = regmap_update_bits(ln->regmap, LN8000_REG_RECOVERY_CTRL,
				 LN8000_REC_AUTO_MASK | LN8000_REC_TBUS_MON_EN |
				 LN8000_REC_TBAT_MON_EN,
				 reg_val);
	if (ret)
		return ret;

	ret = regmap_write(ln->regmap, LN8000_REG_NTC_CTRL,
			   LN8000_NTC_ALARM_DEFAULT & 0xff);
	if (ret)
		return ret;

	ret = regmap_update_bits(ln->regmap, LN8000_REG_TIMER_CTRL,
				 LN8000_TIMER_WDT_EN, 0);
	if (ret)
		return ret;

	/* Pause ADC before updating channel mask, then enter auto-hibernate. */
	ret = regmap_update_bits(ln->regmap, LN8000_REG_ADC_CTRL,
				 LN8000_ADC_MODE_MASK | LN8000_ADC_HIB_DELAY_MASK |
				 LN8000_ADC_NTC_MSB_MASK,
				 FIELD_PREP(LN8000_ADC_MODE_MASK, LN8000_ADC_MODE_SHUTDOWN) |
				 FIELD_PREP(LN8000_ADC_HIB_DELAY_MASK, LN8000_ADC_HIB_DELAY_4S) |
				 FIELD_PREP(LN8000_ADC_NTC_MSB_MASK,
					    LN8000_NTC_ALARM_DEFAULT >> 8));
	if (ret)
		return ret;

	reg_val = LN8000_ADC_CFG_BASE |
		  (ln->tbat_mon ? LN8000_ADC_CFG_TSBAT : 0) |
		  (ln->tbus_mon ? LN8000_ADC_CFG_TSBUS : 0);
	ret = regmap_write(ln->regmap, LN8000_REG_ADC_CFG, reg_val);
	if (ret)
		return ret;

	ret = regmap_update_bits(ln->regmap, LN8000_REG_ADC_CTRL,
				 LN8000_ADC_MODE_MASK,
				 FIELD_PREP(LN8000_ADC_MODE_MASK,
					    LN8000_ADC_MODE_AUTO_HIB));
	if (ret)
		return ret;

	ret = regmap_write(ln->regmap, LN8000_REG_THRESHOLD_CTRL,
			   LN8000_THRESHOLD_CTRL_INIT);
	if (ret)
		return ret;

	return regmap_update_bits(ln->regmap, LN8000_REG_CHARGE_CTRL,
				  LN8000_CHARGE_SW_INIT, LN8000_CHARGE_SW_INIT);
}

static int ln8000_apply_battery_info(struct ln8000_charger *ln)
{
	struct power_supply_battery_info *info;
	unsigned int target_uv = LN8000_VFLOAT_DEFAULT_UV;
	unsigned int ovp_vfloat_uv;
	int ret;

	ret = power_supply_get_battery_info(ln->psy, &info);
	if (ret == -ENOENT || ret == -ENODEV)
		return 0;
	if (ret)
		return ret;

	if (power_supply_battery_info_has_prop(info,
					       POWER_SUPPLY_PROP_CONSTANT_CHARGE_VOLTAGE_MAX))
		target_uv = info->constant_charge_voltage_max_uv;
	else if (power_supply_battery_info_has_prop(info,
						    POWER_SUPPLY_PROP_VOLTAGE_MAX_DESIGN))
		target_uv = info->voltage_max_design_uv;

	/* Hardware VBAT_OVP trips at 1.02x V_FLOAT. */
	if (info->overvoltage_limit_uv > 0) {
		ovp_vfloat_uv = info->overvoltage_limit_uv * 100 / 102;
		target_uv = min(target_uv, ovp_vfloat_uv);
	}

	target_uv = clamp_t(unsigned int, target_uv,
			    LN8000_VFLOAT_MIN_UV, LN8000_VFLOAT_MAX_UV);

	power_supply_put_battery_info(ln->psy, info);

	mutex_lock(&ln->lock);
	ln->vfloat_max_uv = target_uv;
	ret = ln8000_set_vfloat_locked(ln, target_uv);
	mutex_unlock(&ln->lock);
	return ret;
}

static void ln8000_standby_action(void *data)
{
	struct ln8000_charger *ln = data;

	cancel_delayed_work_sync(&ln->monitor_work);
	mutex_lock(&ln->lock);
	ln8000_enter_standby_locked(ln);
	mutex_unlock(&ln->lock);
}

static int ln8000_probe(struct i2c_client *client)
{
	struct power_supply_config psy_cfg = {};
	struct device *dev = &client->dev;
	struct ln8000_charger *ln;
	unsigned int dev_id, iin_ocp_ua, int1, mask;
	int ret;

	ln = devm_kzalloc(dev, sizeof(*ln), GFP_KERNEL);
	if (!ln)
		return -ENOMEM;

	ln->dev = dev;
	ln->regmap = devm_regmap_init_i2c(client, &ln8000_regmap_config);
	if (IS_ERR(ln->regmap))
		return dev_err_probe(dev, PTR_ERR(ln->regmap),
				     "failed to init regmap\n");

	ret = regmap_read(ln->regmap, LN8000_REG_DEVICE_ID, &dev_id);
	if (ret)
		return -ENODEV;
	if (dev_id != LN8000_DEVICE_ID)
		return dev_err_probe(dev, -ENODEV,
				     "unexpected device id 0x%02x\n", dev_id);

	ln->vac_ovp_uv = LN8000_VAC_OVP_DEFAULT_UV;
	device_property_read_u32(dev, "lionsemi,vac-ovp-microvolt",
				 &ln->vac_ovp_uv);

	iin_ocp_ua = LN8000_IIN_OCP_DEFAULT_UA;
	device_property_read_u32(dev, "lionsemi,iin-ocp-microamp", &iin_ocp_ua);
	if (iin_ocp_ua < LN8000_IIN_CFG_MIN_UA + LN8000_IIN_OCP_OFFSET_UA ||
	    iin_ocp_ua > LN8000_IIN_CFG_MAX_UA + LN8000_IIN_OCP_OFFSET_UA)
		return dev_err_probe(dev, -EINVAL,
				     "invalid lionsemi,iin-ocp-microamp: %u\n",
				     iin_ocp_ua);
	ln->iin_limit_ua = iin_ocp_ua - LN8000_IIN_OCP_OFFSET_UA;

	ln->tbus_mon = device_property_read_bool(dev, "lionsemi,tbus-monitor");
	ln->tbat_mon = device_property_read_bool(dev, "lionsemi,tbat-monitor");
	ln->vfloat_uv = LN8000_VFLOAT_DEFAULT_UV;
	ln->vfloat_max_uv = LN8000_VFLOAT_MAX_UV;

	ret = devm_mutex_init(dev, &ln->lock);
	if (ret)
		return ret;

	ret = devm_delayed_work_autocancel(dev, &ln->monitor_work,
					   ln8000_monitor_work);
	if (ret)
		return ret;

	ret = ln8000_soft_reset(ln);
	if (ret)
		return dev_err_probe(dev, ret, "soft reset failed\n");

	mutex_lock(&ln->lock);
	ret = ln8000_hw_init(ln);
	mutex_unlock(&ln->lock);
	if (ret)
		return dev_err_probe(dev, ret, "hardware init failed\n");

	psy_cfg.drv_data = ln;
	psy_cfg.fwnode = dev_fwnode(dev);
	ln->psy = devm_power_supply_register(dev, &ln8000_psy_desc, &psy_cfg);
	if (IS_ERR(ln->psy))
		return dev_err_probe(dev, PTR_ERR(ln->psy),
				     "failed to register power supply\n");

	ret = devm_add_action_or_reset(dev, ln8000_standby_action, ln);
	if (ret)
		return ret;

	ret = ln8000_apply_battery_info(ln);
	if (ret)
		return dev_err_probe(dev, ret, "failed to apply battery info\n");

	mask = LN8000_INT1_ADC_DONE | LN8000_INT1_TIMER;
	if (!ln->tbus_mon && !ln->tbat_mon)
		mask |= LN8000_INT1_NTC_PROT;

	mutex_lock(&ln->lock);
	ret = regmap_write(ln->regmap, LN8000_REG_INT1_MSK, mask);
	if (!ret)
		ret = ln8000_read_int_locked(ln, &int1);
	mutex_unlock(&ln->lock);
	if (ret)
		return dev_err_probe(dev, ret, "failed to configure interrupts\n");

	if (client->irq > 0) {
		ret = devm_request_threaded_irq(dev, client->irq, NULL,
						ln8000_irq_handler,
						IRQF_ONESHOT,
						dev_name(dev), ln);
		if (ret)
			return dev_err_probe(dev, ret,
					     "failed to request irq %d\n",
					     client->irq);
	}

	i2c_set_clientdata(client, ln);
	return 0;
}

static void ln8000_shutdown(struct i2c_client *client)
{
	struct ln8000_charger *ln = i2c_get_clientdata(client);

	cancel_delayed_work_sync(&ln->monitor_work);
	mutex_lock(&ln->lock);
	ln8000_enter_standby_locked(ln);
	mutex_unlock(&ln->lock);
}

static int ln8000_suspend(struct device *dev)
{
	struct ln8000_charger *ln = dev_get_drvdata(dev);
	int ret;

	cancel_delayed_work_sync(&ln->monitor_work);
	mutex_lock(&ln->lock);
	/* Keep the charge pump in standby while the system is suspended. */
	ret = ln8000_enter_standby_locked(ln);
	mutex_unlock(&ln->lock);
	return ret;
}

static int ln8000_resume(struct device *dev)
{
	return 0;
}

static DEFINE_SIMPLE_DEV_PM_OPS(ln8000_pm_ops, ln8000_suspend, ln8000_resume);

static const struct of_device_id ln8000_of_match[] = {
	{ .compatible = "lionsemi,ln8000" },
	{ }
};
MODULE_DEVICE_TABLE(of, ln8000_of_match);

static const struct i2c_device_id ln8000_i2c_id[] = {
	{ "ln8000" },
	{ }
};
MODULE_DEVICE_TABLE(i2c, ln8000_i2c_id);

static struct i2c_driver ln8000_driver = {
	.driver = {
		.name = "ln8000-charger",
		.of_match_table = ln8000_of_match,
		.pm = pm_sleep_ptr(&ln8000_pm_ops),
	},
	.probe = ln8000_probe,
	.shutdown = ln8000_shutdown,
	.id_table = ln8000_i2c_id,
};
module_i2c_driver(ln8000_driver);

MODULE_DESCRIPTION("Lion Semiconductor LN8000 switched-capacitor charger driver");
MODULE_LICENSE("GPL");
