#include "formsettings.h"
#include "ui_formsettings.h"
#include "visualvartiles.h"
#include <QFileDialog>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QVBoxLayout>

FormSettings::FormSettings(QWidget *parent) :
    QWidget(parent),
    ui(new Ui::FormSettings)
{
    // содержимое окна - в прокручиваемой области, чтобы форма помещалась
    // на экранах небольшой высоты
    QWidget *inner = new QWidget;
    ui->setupUi(inner);
    QScrollArea *scroll = new QScrollArea(this);
    scroll->setWidget(inner);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    QVBoxLayout *mainLayout = new QVBoxLayout(this);
    mainLayout->setContentsMargins(0, 0, 0, 0);
    mainLayout->addWidget(scroll);
    setWindowTitle(QString::fromUtf8("Настройки 3DWorld"));
    resize(inner->sizeHint().width() + 30, qMin(inner->sizeHint().height() + 10, 760));

    connect(ui->checkBoxSmoothing,SIGNAL(toggled(bool)),this,SIGNAL(smoothing(bool)));
    connect(ui->checkBoxImagery,SIGNAL(toggled(bool)),this,SIGNAL(imagery(bool)));
    connect(ui->spinBoxStaleSec,SIGNAL(valueChanged(int)),this,SIGNAL(staleTimeout(int)));
    connect(ui->pushButtonRecord,SIGNAL(toggled(bool)),this,SIGNAL(recording(bool)));
    connect(ui->pushButtonPlay,SIGNAL(clicked()),this,SIGNAL(playRecording()));
    ///
    connect(ui->checkBoxFog,SIGNAL(clicked(bool)),this,SIGNAL(fog(bool)));
    connect(ui->checkBoxGrid,SIGNAL(clicked(bool)),this,SIGNAL(grid(bool)));
    connect(ui->checkBoxSky,SIGNAL(clicked(bool)),this,SIGNAL(sky(bool)));
    connect(ui->checkBoxVertLine,SIGNAL(clicked(bool)),this,SIGNAL(vertical(bool)));
    ///
    connect(ui->pushButtonLoadData,SIGNAL(clicked(bool)),this,SIGNAL(loadDataFlight()));
    connect(ui->pushButtonLoadLand,SIGNAL(clicked(bool)),this,SIGNAL(loadLand()));
    ///
    connect(ui->checkBoxILS,SIGNAL(clicked(bool)),this,SIGNAL(ils(bool)));
    connect(ui->checkBoxInfo,SIGNAL(clicked(bool)),this,SIGNAL(info(bool)));
    ///
    connect(ui->checkBoxLand,SIGNAL(clicked(bool)),this,SIGNAL(terra(bool)));

    connect(ui->spinBoxFreq,SIGNAL(valueChanged(int)),this,SIGNAL(freq(int)));
    connect(ui->doubleSpinBoxMulTime,SIGNAL(valueChanged(double)),this,SIGNAL(multTime(double)));
    connect(ui->doubleSpinBoxFog,SIGNAL(valueChanged(double)),this,SIGNAL(densityFog(double)));
    connect(ui->doubleSpinBoxSizeScene,SIGNAL(valueChanged(double)),this,SIGNAL(sizeScene(double)));
    connect(ui->doubleSpinBoxOffsetX,SIGNAL(valueChanged(double)),this,SIGNAL(offsetMapX(double)));
    connect(ui->doubleSpinBoxOffsetZ,SIGNAL(valueChanged(double)),this,SIGNAL(offsetMapZ(double)));
    connect(ui->doubleSpinBoxRot,SIGNAL(valueChanged(double)),this,SIGNAL(rotateMap(double)));
    connect(ui->pushButtonTerrainOnline,&QPushButton::clicked,this,[this]()
    {
        if(ui->checkBoxTerrainStreaming->isChecked())
            emit terrainStreaming(true,
                                  ui->doubleSpinBoxLat->value(),
                                  ui->doubleSpinBoxLon->value());
        else
            emit loadTerrainOnline(ui->doubleSpinBoxLat->value(),
                                   ui->doubleSpinBoxLon->value(),
                                   ui->doubleSpinBoxAreaKm->value());
    });
    connect(ui->checkBoxTerrainStreaming,&QCheckBox::toggled,this,[this](bool on)
    {
        // при подгрузке размер области не нужен - она следует за камерой
        updateTerrainControls();
        emit terrainStreaming(on,
                              ui->doubleSpinBoxLat->value(),
                              ui->doubleSpinBoxLon->value());
    });
    connect(ui->comboTerrainSource, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int index) {
        updateTerrainControls();
        emit terrainSourceChanged(index == 1, ui->doubleSpinBoxLat->value(), ui->doubleSpinBoxLon->value());
    });
    connect(ui->pushButtonVisualVar, &QPushButton::clicked, this, [this] {
        const QString path = QFileDialog::getOpenFileName(this, tr("Настройки растровой карты"),
                                                          visualVarSettings, tr("JSON (*.json)"));
        if (!path.isEmpty())
            emit visualVarSettingsChanged(path);
    });
    connect(ui->pushButtonElevation, &QPushButton::clicked, this, [this] {
        const QString path = QFileDialog::getExistingDirectory(this, tr("Папка высот Terrarium"),
                                                                elevationDirectory);
        if (!path.isEmpty())
            emit elevationDirectoryChanged(path);
    });
    connect(ui->pushButtonSasCache, &QPushButton::clicked, this, [this] {
        const QString path = QFileDialog::getExistingDirectory(this, tr("Кэш SAS.Planet"), sasDirectory);
        if (!path.isEmpty())
            emit sasDirectoryChanged(path);
    });
    connect(ui->pushButtonClearSasCache, &QPushButton::clicked, this, [this] { emit sasDirectoryChanged({}); });
    connect(ui->comboSasLayer, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int index) {
        if (index >= 0)
            emit sasLayerChanged(ui->comboSasLayer->itemData(index).toString());
    });
    connect(ui->comboSasRoadLayer, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int index) {
        if (index >= 0)
            emit sasRoadLayerChanged(ui->comboSasRoadLayer->itemData(index).toString());
    });
    setSasRoadLayers(false, {}, {});
    updateTerrainControls();

    ui->dateTimeSky->setTimeSpec(Qt::UTC);
    ui->dateTimeSky->setDateTime(QDateTime::currentDateTimeUtc());
    const auto updateSky = [this] {
        const bool stars = ui->checkBoxStars->isChecked();
        const bool fixed = ui->checkBoxFixedSkyTime->isChecked();
        ui->checkBoxFixedSkyTime->setEnabled(stars);
        ui->dateTimeSky->setEnabled(stars && fixed);
        emit astronomicalSky(stars, fixed ? ui->dateTimeSky->dateTime() : QDateTime());
    };
    connect(ui->checkBoxStars, &QCheckBox::toggled, this, updateSky);
    connect(ui->checkBoxFixedSkyTime, &QCheckBox::toggled, this, updateSky);
    connect(ui->dateTimeSky, &QDateTimeEdit::dateTimeChanged, this, updateSky);
    connect(ui->checkBoxGroundTrack, &QCheckBox::toggled, this, &FormSettings::groundTrack);
    connect(ui->checkBoxVectorMap, &QCheckBox::toggled, this, &FormSettings::vectorMapLoading);
    connect(ui->checkBoxBuildings, &QCheckBox::toggled, this, &FormSettings::buildingsVisible);
    connect(ui->pushButtonBuildings, &QPushButton::clicked, this, [this] {
        const QString file = QFileDialog::getOpenFileName(this, tr("Векторная карта зданий"),
                                                          {}, tr("GeoJSON (*.geojson *.json)"));
        if (!file.isEmpty())
            emit buildingFileSelected(file);
    });
    connect(ui->pushButtonFlightDisplay, &QPushButton::clicked, this, &FormSettings::flightDisplayRequested);
    connect(ui->pushButtonGlobe, &QPushButton::clicked, this, &FormSettings::globeRequested);
    updateSky();

    ui->spinPropellerRpm->setMaximum(AircraftControls::maxPropellerRpm);
    const auto updateAircraft = [this] {
        const bool manual = ui->checkBoxAircraftPreview->isChecked();
        ui->checkBoxGearDown->setEnabled(manual);
        for (auto *spin : {ui->spinFlaps, ui->spinAileron, ui->spinElevator, ui->spinRudder, ui->spinPropellerRpm})
            spin->setEnabled(manual);
        AircraftControls controls;
        controls.gear = ui->checkBoxGearDown->isChecked() ? 1.0f : 0.0f;
        controls.flaps = ui->spinFlaps->value();
        controls.aileron = ui->spinAileron->value();
        controls.elevator = ui->spinElevator->value();
        controls.rudder = ui->spinRudder->value();
        controls.rpm = ui->spinPropellerRpm->value();
        emit aircraftPreviewChanged(manual, controls);
    };
    connect(ui->checkBoxAircraftPreview, &QCheckBox::toggled, this, updateAircraft);
    connect(ui->checkBoxGearDown, &QCheckBox::toggled, this, updateAircraft);
    for (auto *spin : {ui->spinFlaps, ui->spinAileron, ui->spinElevator, ui->spinRudder, ui->spinPropellerRpm})
        connect(spin, QOverload<int>::of(&QSpinBox::valueChanged), this, updateAircraft);
    connect(ui->checkBoxNavigationLights, &QCheckBox::toggled, this, &FormSettings::navigationLights);
    updateAircraft();
}

void FormSettings::showAstronomicalTime(const QDateTime &time)
{
    const QSignalBlocker stars(ui->checkBoxStars);
    const QSignalBlocker fixed(ui->checkBoxFixedSkyTime);
    const QSignalBlocker editor(ui->dateTimeSky);
    ui->checkBoxStars->setChecked(true);
    ui->checkBoxFixedSkyTime->setEnabled(true);
    ui->checkBoxFixedSkyTime->setChecked(time.isValid());
    ui->dateTimeSky->setEnabled(time.isValid());
    if (time.isValid())
        ui->dateTimeSky->setDateTime(time.toUTC());
    emit astronomicalSky(true, time.isValid() ? ui->dateTimeSky->dateTime() : QDateTime());
}

void FormSettings::setTerrainSource(bool offline, const QString &settingsFile, const QString &directory)
{
    visualVarSettings = settingsFile;
    elevationDirectory = directory;
    const QSignalBlocker blocker(ui->comboTerrainSource);
    ui->comboTerrainSource->setCurrentIndex(offline ? 1 : 0);
    if (!settingsFile.isEmpty())
        ui->pushButtonVisualVar->setToolTip(settingsFile);
    if (!directory.isEmpty())
        ui->pushButtonElevation->setToolTip(directory);
    updateTerrainControls();
}

void FormSettings::setSasCache(const QString &directory, const QStringList &layers, const QString &active)
{
    sasDirectory = directory;
    const QSignalBlocker blocker(ui->comboSasLayer);
    ui->comboSasLayer->clear();
    for (const auto &layer : layers)
        ui->comboSasLayer->addItem(VisualVarTiles::layerName(layer), layer);
    ui->comboSasLayer->setCurrentIndex(ui->comboSasLayer->findData(active));
    ui->comboSasLayer->setVisible(!layers.isEmpty());
    ui->pushButtonClearSasCache->setEnabled(!directory.isEmpty());
    ui->pushButtonSasCache->setToolTip(directory.isEmpty() ? tr("Папка cache или папка растрового слоя SAS.Planet") : directory);
}

void FormSettings::setSasRoadLayers(bool cacheAvailable, const QStringList &layers, const QString &active)
{
    auto *combo = ui->comboSasRoadLayer;
    const QSignalBlocker blocker(combo);
    combo->clear();
    combo->addItem(tr("Авто"), QStringLiteral("auto"));
    for (const auto &layer : {QStringLiteral("both"), QStringLiteral("yahyb")}) {
        const QString label = layer == QLatin1String("both") ? tr("Google") : tr("Яндекс");
        combo->addItem(layers.contains(layer) ? label : tr("%1 · нет в кэше").arg(label), layer);
    }
    combo->addItem(tr("Без дорог"), QStringLiteral("none"));
    combo->setCurrentIndex(qMax(0, combo->findData(active)));
    combo->setEnabled(cacheAvailable);
}

void FormSettings::updateTerrainControls()
{
    const bool offline = ui->comboTerrainSource->currentIndex() == 1;
    const bool streaming = ui->checkBoxTerrainStreaming->isChecked();
    ui->pushButtonTerrainOnline->setText(streaming ? tr("Обновить тайлы") : tr("Загрузить район"));
    ui->pushButtonTerrainOnline->setEnabled(!offline);
    ui->doubleSpinBoxAreaKm->setEnabled(!offline && !streaming);
    ui->pushButtonVisualVar->setEnabled(offline);
    ui->pushButtonElevation->setEnabled(offline);
}

void FormSettings::setTerrainStreamingChecked(bool value, double lat, double lon)
{
    ui->doubleSpinBoxLat->setValue(lat);
    ui->doubleSpinBoxLon->setValue(lon);
    ui->checkBoxTerrainStreaming->blockSignals(true);
    ui->checkBoxTerrainStreaming->setChecked(value);
    ui->checkBoxTerrainStreaming->blockSignals(false);
    updateTerrainControls();
}
void FormSettings::setNetStatus(const QString &text)
{
    ui->labelNetStatus->setText(text);
}
void FormSettings::setRecordingChecked(bool value)
{
    ui->pushButtonRecord->blockSignals(true);
    ui->pushButtonRecord->setChecked(value);
    ui->pushButtonRecord->blockSignals(false);
}
void FormSettings::setTerrainStatus(const QString &text)
{
    ui->labelTerrainStatus->setText(text);
}

void FormSettings::setBuildingStatus(const QString &text)
{
    ui->labelBuildingStatus->setText(text);
}

FormSettings::~FormSettings()
{
    delete ui;
}

