// SPDX-License-Identifier: GPL-2.0
/*
 * Regulator-backed gpufreq power bridge for mainline Panfrost on MT6877.
 *
 * MediaTek's gpufreq_mt6877 owns the GPU buck, MTCMOS and clock gates and
 * powers the block off at probe end unless a client calls
 * gpufreq_power_control(GPU_PWR_ON). Panfrost uses standard regulator
 * consumers, so expose gpufreq's power state as a "mali" regulator.
 *
 * This only calls gpufreq's existing power-on/off sequencing; it does not
 * set, scale or override any voltage.
 */

#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/regulator/driver.h>
#include <linux/regulator/of_regulator.h>

#include <gpufreq_v2_legacy.h>

struct gpufreq_panfrost_reg {
	struct mutex lock;
	bool enabled;
};

static int gpufreq_panfrost_enable(struct regulator_dev *rdev)
{
	struct gpufreq_panfrost_reg *priv = rdev_get_drvdata(rdev);
	int ret;

	mutex_lock(&priv->lock);
	if (!gpufreq_power_ctrl_enable()) {
		mutex_unlock(&priv->lock);
		return -ENODEV;
	}
	/* If gpufreq re-probed while Panfrost stayed bound, it powered the
	 * block off at probe end; resync before deciding to power on.
	 */
	if (priv->enabled && gpufreq_get_power_state() == GPU_PWR_OFF)
		priv->enabled = false;

	if (!priv->enabled) {
		/* __gpufreq_power_control() increments power_count before its
		 * buck/MTCMOS/clock steps and does not roll back on failure,
		 * while gpufreq_get_power_state() returns ON for any positive
		 * count. Undo this bridge's failed attempt immediately so the
		 * power_count == 1 hardware power-on sequence still runs on retry.
		 */
		ret = gpufreq_power_control(GPU_PWR_ON);
		if (ret < 0) {
			int off_ret = gpufreq_power_control(GPU_PWR_OFF);

			if (off_ret < 0)
				dev_warn(rdev_get_dev(rdev),
					 "failed to roll back power_count: %d\n",
					 off_ret);
			mutex_unlock(&priv->lock);
			return ret;
		}
		priv->enabled = true;
	}
	mutex_unlock(&priv->lock);

	return 0;
}

static int gpufreq_panfrost_disable(struct regulator_dev *rdev)
{
	struct gpufreq_panfrost_reg *priv = rdev_get_drvdata(rdev);
	int ret = 0;

	mutex_lock(&priv->lock);
	if (priv->enabled) {
		if (!gpufreq_power_ctrl_enable() ||
		    gpufreq_get_power_state() == GPU_PWR_OFF) {
			priv->enabled = false;
		} else {
			ret = gpufreq_power_control(GPU_PWR_OFF);
			if (ret < 0) {
				mutex_unlock(&priv->lock);
				return ret;
			}
			priv->enabled = false;
		}
	}
	mutex_unlock(&priv->lock);

	return 0;
}

static int gpufreq_panfrost_is_enabled(struct regulator_dev *rdev)
{
	struct gpufreq_panfrost_reg *priv = rdev_get_drvdata(rdev);
	int enabled;

	mutex_lock(&priv->lock);
	enabled = priv->enabled &&
		  gpufreq_power_ctrl_enable() &&
		  gpufreq_get_power_state() == GPU_PWR_ON;
	mutex_unlock(&priv->lock);

	return enabled;
}

static const struct regulator_ops gpufreq_panfrost_ops = {
	.enable = gpufreq_panfrost_enable,
	.disable = gpufreq_panfrost_disable,
	.is_enabled = gpufreq_panfrost_is_enabled,
};

static const struct regulator_desc gpufreq_panfrost_desc = {
	.name = "mali",
	.type = REGULATOR_VOLTAGE,
	.owner = THIS_MODULE,
	.ops = &gpufreq_panfrost_ops,
	.of_match = "gpu-panfrost-regulator",
};

static int gpufreq_panfrost_probe(struct platform_device *pdev)
{
	struct gpufreq_panfrost_reg *priv;
	struct regulator_init_data *init_data;
	struct regulator_config config = { };
	struct regulator_dev *rdev;

	/* gpufreq_mt6877 registers gpufreq_fp at the end of its probe. Defer
	 * until it is ready, otherwise gpufreq_power_control() silently
	 * succeeds without actually powering the GPU on.
	 */
	if (!gpufreq_power_ctrl_enable())
		return -EPROBE_DEFER;

	priv = devm_kzalloc(&pdev->dev, sizeof(*priv), GFP_KERNEL);
	if (!priv)
		return -ENOMEM;

	init_data = of_get_regulator_init_data(&pdev->dev, pdev->dev.of_node,
					       &gpufreq_panfrost_desc);
	if (!init_data)
		return -ENOMEM;

	mutex_init(&priv->lock);
	config.dev = &pdev->dev;
	config.of_node = pdev->dev.of_node;
	config.init_data = init_data;
	config.driver_data = priv;

	rdev = devm_regulator_register(&pdev->dev, &gpufreq_panfrost_desc,
				       &config);
	if (IS_ERR(rdev))
		return PTR_ERR(rdev);

	platform_set_drvdata(pdev, rdev);
	return 0;
}

static const struct of_device_id gpufreq_panfrost_of_match[] = {
	{ .compatible = "mediatek,mt6877-panfrost-regulator" },
	{ }
};
MODULE_DEVICE_TABLE(of, gpufreq_panfrost_of_match);

static struct platform_driver gpufreq_panfrost_driver = {
	.probe = gpufreq_panfrost_probe,
	.driver = {
		.name = "mt6877-panfrost-regulator",
		.of_match_table = gpufreq_panfrost_of_match,
	},
};
module_platform_driver(gpufreq_panfrost_driver);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("MT6877 gpufreq power bridge regulator for Panfrost");
MODULE_SOFTDEP("pre: mtk_gpufreq_mt6877");
