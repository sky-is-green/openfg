#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Train and evaluate the EASU-vs-neural tile-benefit gate.

The gate is intentionally simple: handcrafted features plus gradient-boosted
trees or logistic regression. It predicts the per-tile LPIPS benefit of running
the neural upscaler instead of EASU+RCAS. HD2 remains held out.

Example:

    python3 tools/scaler-lab/train_gate.py \
      --tiles runs/gate-v1/tiles.npz \
      --out runs/gate-v1/gate.joblib
"""

import argparse
import json
from pathlib import Path

import joblib
import numpy as np
from scipy.stats import spearmanr
from sklearn.ensemble import HistGradientBoostingClassifier, HistGradientBoostingRegressor
from sklearn.inspection import permutation_importance
from sklearn.linear_model import LogisticRegression
from sklearn.metrics import roc_auc_score
from sklearn.pipeline import make_pipeline
from sklearn.preprocessing import StandardScaler


def split_data(data, split):
    mask = data["split"] == split
    features = data["features"][mask]
    delta = data["lpips_easu"][mask] - data["lpips_neural"][mask]
    return features, delta


def select_budget(scores, delta, fraction):
    count = max(1, int(round(len(scores) * fraction)))
    order = np.argsort(-scores)[:count]
    positive = np.maximum(delta, 0.0)
    total = positive.sum()
    captured = positive[order].sum()
    oracle_order = np.argsort(-delta)[:count]
    oracle = positive[oracle_order].sum()
    return {
        "fraction": fraction,
        "selected": count,
        "precision": float((delta[order] > 0).mean()),
        "delta_capture": float(captured / total) if total > 0 else 0.0,
        "oracle_capture": float(oracle / total) if total > 0 else 0.0,
        "gain_captured_vs_oracle": (float(captured / oracle)
                                    if oracle > 0 else 0.0),
    }


def evaluate(name, scores, delta):
    wins = delta > 0
    result = {
        "name": name,
        "tiles": len(delta),
        "win_rate": float(wins.mean()),
        "mean_delta": float(delta.mean()),
        "auroc": float(roc_auc_score(wins, scores)),
        "spearman": float(spearmanr(scores, delta).statistic),
        "budgets": [],
    }
    for fraction in (0.10, 0.25, 0.50, 0.75):
        result["budgets"].append(select_budget(scores, delta, fraction))
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--tiles", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--metrics", type=Path,
                        help="Metrics JSON; default next to --out")
    parser.add_argument("--drop-mask", action=argparse.BooleanOptionalAction,
                        default=True,
                        help="Drop mask_frac so the gate does not require a UI mask")
    parser.add_argument("--drop-features", default="",
                        help="Comma-separated extra feature names to drop")
    parser.add_argument("--logistic-c", type=float, default=1.0,
                        help="Inverse L2 strength for the logistic gate; "
                             "LOO-CV over the training games picked ~10")
    parser.add_argument("--seed", type=int, default=1234)
    parser.add_argument("--iterations", type=int, default=250)
    parser.add_argument("--target-quantile", type=float, default=0.50,
                        help="Train the gate to rank meaningful wins above "
                             "this quantile of positive LPIPS gains")
    args = parser.parse_args()

    data = np.load(args.tiles, allow_pickle=False)
    feature_path = args.tiles.with_name(args.tiles.stem + ".features.json")
    feature_info = json.loads(feature_path.read_text(encoding="utf-8"))
    feature_names = list(feature_info["features"])
    features = data["features"].astype(np.float32)
    keep = np.ones(features.shape[1], dtype=bool)
    if args.drop_mask and "mask_frac" in feature_names:
        keep[feature_names.index("mask_frac")] = False
    for name in (part.strip() for part in args.drop_features.split(",")):
        if name and name in feature_names:
            keep[feature_names.index(name)] = False
    features = features[:, keep]
    names = [name for name, use in zip(feature_names, keep) if use]

    train_x, train_delta = split_data(data, "train")
    val_x, val_delta = split_data(data, "val")
    test_x, test_delta = split_data(data, "test")
    train_x = train_x[:, keep]
    val_x = val_x[:, keep]
    test_x = test_x[:, keep]
    print(f"train {len(train_delta)} val {len(val_delta)} "
          f"test {len(test_delta)} tiles; {len(names)} features")

    # Regression on the signed LPIPS delta is the primary ranking score.
    regressor = HistGradientBoostingRegressor(
        loss="squared_error", learning_rate=0.05, max_iter=args.iterations,
        max_leaf_nodes=31, l2_regularization=1.0, random_state=args.seed,
        early_stopping=False)
    regressor.fit(train_x, train_delta,
                  sample_weight=np.clip(np.abs(train_delta) * 20.0, 0.05, 5.0))
    reg_scores = {
        "train": regressor.predict(train_x),
        "val": regressor.predict(val_x),
        "test": regressor.predict(test_x),
    }

    # Probability of a neural win is a useful comparison and gives AUROC.
    classifier = HistGradientBoostingClassifier(
        learning_rate=0.05, max_iter=args.iterations, max_leaf_nodes=31,
        l2_regularization=1.0, random_state=args.seed, early_stopping=False)
    classifier.fit(
        train_x, (train_delta > 0).astype(np.int8),
        sample_weight=np.clip(np.abs(train_delta) * 20.0, 0.05, 5.0))
    clf_scores = {
        "train": classifier.predict_proba(train_x)[:, 1],
        "val": classifier.predict_proba(val_x)[:, 1],
        "test": classifier.predict_proba(test_x)[:, 1],
    }

    # Logistic regression is the interpretable model. Train it on meaningful
    # wins rather than every microscopic positive delta; this ranks the tiles
    # that actually move the full-frame LPIPS.
    positive = train_delta[train_delta > 0]
    if len(positive) == 0:
        target_threshold = 0.0
    else:
        target_threshold = float(np.quantile(positive, args.target_quantile))
    logistic = make_pipeline(
        StandardScaler(),
        LogisticRegression(C=args.logistic_c, max_iter=3000,
                           class_weight="balanced", random_state=args.seed))
    logistic.fit(train_x,
                 (train_delta > target_threshold).astype(np.int8))
    log_scores = {
        "train": logistic.predict_proba(train_x)[:, 1],
        "val": logistic.predict_proba(val_x)[:, 1],
        "test": logistic.predict_proba(test_x)[:, 1],
    }

    results = {
        "regressor": {
            split: evaluate(f"regressor/{split}", reg_scores[split],
                            {"train": train_delta, "val": val_delta,
                             "test": test_delta}[split])
            for split in ("train", "val", "test")
        },
        "classifier": {
            split: evaluate(f"classifier/{split}", clf_scores[split],
                            {"train": train_delta, "val": val_delta,
                             "test": test_delta}[split])
            for split in ("train", "val", "test")
        },
        "logistic": {
            split: evaluate(f"logistic/{split}", log_scores[split],
                            {"train": train_delta, "val": val_delta,
                             "test": test_delta}[split])
            for split in ("train", "val", "test")
        },
    }

    # Feature importance from the regressor on a test subset.
    sample = np.random.default_rng(args.seed).choice(
        len(test_x), size=min(4000, len(test_x)), replace=False)
    importance = permutation_importance(
        regressor, test_x[sample], test_delta[sample],
        n_repeats=5, random_state=args.seed, scoring="neg_mean_absolute_error")
    order = np.argsort(-importance.importances_mean)
    top_features = [
        {"feature": names[index],
         "importance": float(importance.importances_mean[index])}
        for index in order[:15]
    ]

    metrics = {
        "tiles": int(len(data["features"])),
        "feature_names": names,
        "drop_mask": bool(args.drop_mask),
        "target_quantile": float(args.target_quantile),
        "target_threshold": target_threshold,
        "splits": {
            "train": int(len(train_delta)),
            "val": int(len(val_delta)),
            "test": int(len(test_delta)),
        },
        "results": results,
        "top_features": top_features,
    }
    args.out.parent.mkdir(parents=True, exist_ok=True)
    joblib.dump({
        "model": regressor,
        "classifier": classifier,
        "logistic": logistic,
        "feature_names": names,
        "drop_mask": bool(args.drop_mask),
        "target_quantile": float(args.target_quantile),
        "target_threshold": target_threshold,
    }, args.out)
    metrics_path = args.metrics or args.out.with_name(
        args.out.stem + ".metrics.json")
    metrics_path.write_text(json.dumps(metrics, indent=2) + "\n",
                            encoding="utf-8")

    for model_name in ("regressor", "classifier", "logistic"):
        test = results[model_name]["test"]
        print(f"\n{model_name} test: AUROC {test['auroc']:.4f} "
              f"spearman {test['spearman']:.4f} "
              f"win-rate {test['win_rate']:.3f}")
        for row in test["budgets"]:
            print(f"  {row['fraction']:.0%} tiles: "
                  f"precision {row['precision']:.3f} "
                  f"delta-capture {row['delta_capture']:.3f} "
                  f"vs-oracle {row['gain_captured_vs_oracle']:.3f}")
    print("\ntop features")
    for row in top_features:
        print(f"  {row['feature']:<28} {row['importance']:.6f}")
    print(f"\nwrote {args.out}")
    print(f"wrote {metrics_path}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
