from __future__ import annotations

from dataclasses import dataclass
from typing import Dict, List, Tuple


@dataclass
class SubstrateComponent:
    """Representa un componente del sustrato y sus aportes relativos (0.0 a 1.0)."""

    name: str
    fraction: float          # Proporción en la mezcla (deben sumar ~1.0)
    moisture_retention: float
    drainage: float
    aeration: float
    compaction_resistance: float
    nutrient_capacity: float
    ph_buffer: float         # Qué tan estable mantiene el pH


@dataclass
class SubstrateEvaluation:
    ph: float
    ph_score: float
    moisture_score: float
    drainage_score: float
    aeration_score: float
    compaction_resistance_score: float
    nutrient_score: float
    root_growth_index: float
    overall_score: float
    alerts: List[str]


def _range_score(value: float, ideal_min: float, ideal_max: float, tolerance: float) -> float:
    """Devuelve un puntaje de 0 a 100 según qué tan cerca esté el valor del rango ideal."""
    if ideal_min <= value <= ideal_max:
        return 100.0
    distance = (ideal_min - value) if value < ideal_min else (value - ideal_max)
    score = max(0.0, 1.0 - (distance / tolerance)) * 100.0
    return round(score, 2)


class CannabisSubstrate:
    """Modelo de mezcla y diagnóstico de sustrato para cultivo en tierra/turba/coco."""

    IDEAL_PH_RANGE: Tuple[float, float] = (5.8, 6.5)  # Ajustable según medio (ej. coco ~5.8-6.2)
    IDEAL_MOISTURE_RANGE: Tuple[float, float] = (0.55, 0.75)
    IDEAL_DRAINAGE_RANGE: Tuple[float, float] = (0.65, 0.85)
    IDEAL_AERATION_RANGE: Tuple[float, float] = (0.70, 0.90)

    def __init__(self, components: List[SubstrateComponent], measured_ph: float) -> None:
        self.components = components
        self.measured_ph = measured_ph
        self._validate_fractions()

    def _validate_fractions(self) -> None:
        total = sum(c.fraction for c in self.components)
        if not (0.98 <= total <= 1.02):
            raise ValueError(
                f"Las fracciones del sustrato deben sumar ~1.0 (actual: {total:.2f})."
            )

    def _weighted_prop(self, attr: str) -> float:
        return sum(c.fraction * getattr(c, attr) for c in self.components)

    def evaluate(self) -> SubstrateEvaluation:
        moisture = self._weighted_prop("moisture_retention")
        drainage = self._weighted_prop("drainage")
        aeration = self._weighted_prop("aeration")
        compaction_res = self._weighted_prop("compaction_resistance")
        nutrients = self._weighted_prop("nutrient_capacity")

        ph_score = _range_score(self.measured_ph, *self.IDEAL_PH_RANGE, tolerance=1.2)
        moisture_score = _range_score(moisture, *self.IDEAL_MOISTURE_RANGE, tolerance=0.35)
        drainage_score = _range_score(drainage, *self.IDEAL_DRAINAGE_RANGE, tolerance=0.35)
        aeration_score = _range_score(aeration, *self.IDEAL_AERATION_RANGE, tolerance=0.35)
        compaction_score = round(compaction_res * 100.0, 2)
        nutrient_score = round(nutrients * 100.0, 2)

        # Velocidad/facilidad de crecimiento radicular: depende de O2, drenaje y baja compactación
        root_growth_index = round(
            0.40 * aeration_score
            + 0.30 * drainage_score
            + 0.30 * compaction_score,
            2,
        )

        # Puntaje global ponderado (pH y equilibrio agua/aire tienen mayor peso)
        overall_score = round(
            0.22 * ph_score
            + 0.16 * moisture_score
            + 0.18 * drainage_score
            + 0.20 * aeration_score
            + 0.12 * compaction_score
            + 0.12 * nutrient_score,
            2,
        )

        alerts: List[str] = []
        if not (self.IDEAL_PH_RANGE[0] <= self.measured_ph <= self.IDEAL_PH_RANGE[1]):
            alerts.append(
                f"pH fuera de rango ({self.measured_ph:.2f}); objetivo: "
                f"{self.IDEAL_PH_RANGE[0]}–{self.IDEAL_PH_RANGE[1]}."
            )
        if compaction_res < 0.65:
            alerts.append("Riesgo de compactación con el riego; considera añadir perlita o cáscara.")
        if drainage < 0.60:
            alerts.append("Drenaje lento; puede haber encharcamiento y estrés radicular.")
        if moisture < 0.45:
            alerts.append("Retención de humedad baja; riegos más frecuentes necesarios.")
        if aeration < 0.65:
            alerts.append("Oxigenación insuficiente en la zona radicular.")

        return SubstrateEvaluation(
            ph=self.measured_ph,
            ph_score=ph_score,
            moisture_score=moisture_score,
            drainage_score=drainage_score,
            aeration_score=aeration_score,
            compaction_resistance_score=compaction_score,
            nutrient_score=nutrient_score,
            root_growth_index=root_growth_index,
            overall_score=overall_score,
            alerts=alerts,
        )

    def watering_recommendation(self, runoff_ec_or_ppm: float | None = None) -> Dict[str, str]:
        """Sugerencia práctica de riego basada en la evaluación actual."""
        ev = self.evaluate()
        if ev.root_growth_index >= 80 and ev.ph_score == 100:
            cadence = "Riego moderado con 10-20% de drenaje (runoff)."
        elif ev.drainage_score < 60:
            cadence = "Espaciar riegos y verificar agujeros/aireación de maceta."
        else:
            cadence = "Ajustar volumen y revisar pH de entrada antes de fertilizar."

        advice = {"riego": cadence}
        if runoff_ec_or_ppm is not None:
            advice["nutrientes"] = (
                "EC/PPM alta: hacer lavado suave con agua a pH ajustado."
                if runoff_ec_or_ppm > 2.2
                else "Nivel de sales dentro de margen operativo."
            )
        return advice


if __name__ == "__main__":
    # Ejemplo de mezcla equilibrada (turba/fibra + aireación + materia orgánica)
    mezcla_ideal = [
        SubstrateComponent("Turba rubia / Coco", 0.50, 0.85, 0.70, 0.75, 0.72, 0.65, 0.70),
        SubstrateComponent("Perlita expandida", 0.25, 0.35, 0.98, 0.98, 0.92, 0.10, 0.85),
        SubstrateComponent("Humus de lombriz / Compost", 0.15, 0.80, 0.45, 0.55, 0.55, 0.95, 0.80),
        SubstrateComponent("Fibra de corteza / Arlita", 0.10, 0.45, 0.92, 0.90, 0.90, 0.30, 0.75),
    ]

    sustrato = CannabisSubstrate(components=mezcla_ideal, measured_ph=6.2)
    resultado = sustrato.evaluate()

    print(f"Puntaje global: {resultado.overall_score}/100")
    print(f"Índice de desarrollo radicular: {resultado.root_growth_index}/100")
    print(
        f"pH: {resultado.ph} ({resultado.ph_score}) | "
        f"Humedad: {resultado.moisture_score} | "
        f"Drenaje: {resultado.drainage_score} | "
        f"Aireación: {resultado.aeration_score} | "
        f"Anticompactación: {resultado.compaction_resistance_score} | "
        f"Nutrientes: {resultado.nutrient_score}"
    )
    print("Alertas:", resultado.alerts or "Ninguna")
    print("Recomendación:", sustrato.watering_recommendation(runoff_ec_or_ppm=1.6))
