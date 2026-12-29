#include "view3DTerrain.h"
#include <QApplication>
#include "dataPath.h"
#include <cmath>
#include <limits>
View3DTerrain::View3DTerrain(QWidget *parent):QGLWidget(parent)
{
    dialog=new QFileDialog(this);
    dialog->setFileMode(QFileDialog::ExistingFile);
    dialog->setNameFilter(("File with Height (*.asc)"));
    dialog->setDirectory(qApp->applicationDirPath());
    file    = new QFile;
    mapH    = new TASCII_MAP;
    stream  = new QTextStream(file);
    threadParser  = new ThreadParser;
    loadCompleate = false;
    version       = 0;
    requested     = false;
    connect(dialog,SIGNAL(accepted()),this,SLOT(slotAccepted()));
    connect(threadParser,SIGNAL(finished()),this,SLOT(slotThreadFinished()));

    downloader = new TerrainDownloader(this);
    connect(downloader,SIGNAL(progress(int,int)),this,SLOT(slotDownloadProgress(int,int)));
    connect(downloader,SIGNAL(finished(QString)),this,SLOT(slotDownloadFinished(QString)));
    connect(downloader,SIGNAL(failed(QString)),this,SLOT(slotDownloadFailed(QString)));
}
void View3DTerrain::loadFromInternet(double lat, double lon, double sizeKm)
{
    requested = true;
    if(downloader->isRunning())
        return;
    // статус выставляется до запуска: при тайлах из кэша загрузка
    // завершается сразу внутри start()
    emit status(QString::fromUtf8("Загрузка рельефа..."));
    downloader->start(lat, lon, sizeKm);
}
void View3DTerrain::slotDownloadProgress(int done, int total)
{
    emit status(QString::fromUtf8("Загрузка рельефа: %1 из %2 тайлов").arg(done).arg(total));
}
void View3DTerrain::slotDownloadFinished(const QString &fileName)
{
    emit status(QString::fromUtf8("Рельеф загружен: %1").arg(QFileInfo(fileName).fileName()));
    qDebug("Terrain saved to %s", qPrintable(fileName));
    openTerrainMap(fileName);
}
void View3DTerrain::slotDownloadFailed(const QString &message)
{
    emit status(message);
    qWarning("%s", qPrintable(message));
}
void View3DTerrain::openFileWithTerrain()
{
    dialog->exec();
}
void openFileWithMapColor()
{

}
bool View3DTerrain::openTerrainMap(QString nameFile)
{
    QString path = findDataFile(nameFile);
    if(QFileInfo::exists(path) == false)
    {
        qWarning("Terrain file not found: %s", qPrintable(nameFile));
        return false;
    }
    loadFile(path);
    return true;
}

std::optional<double> View3DTerrain::elevationAt(double latitude, double longitude) const
{
    if (!loadCompleate)
        return std::nullopt;
    const auto &map = *mapH;
    if (!std::isfinite(map.xllcorner) || !std::isfinite(map.yllcorner) || !std::isfinite(map.cellsize))
        return std::nullopt;
    double east = std::remainder(longitude - map.xllcorner, 360.0);
    if (east < -1e-10)
        east += 360.0;
    const double rawCol = east / map.cellsize;
    const double rawRow = (map.nrows - 1) - (latitude - map.yllcorner) / map.cellsize;
    constexpr double tolerance = 1e-7;
    if (rawRow < -tolerance || rawCol < -tolerance || rawRow > map.nrows - 1 + tolerance || rawCol > map.ncols - 1 + tolerance)
        return std::nullopt;
    const double col = qBound(0.0, rawCol, double(map.ncols - 1));
    const double row = qBound(0.0, rawRow, double(map.nrows - 1));
    const int i = qMin(int(row), int(map.nrows - 2));
    const int j = qMin(int(col), int(map.ncols - 2));
    const double u = col - j, v = row - i;
    double height = 0.0;
    const auto add = [&](int y, int x, double weight) {
        if (weight <= 0.0)
            return true;
        if (!map.validElevation[y].testBit(x))
            return false;
        height += weight * map.data[y][x];
        return true;
    };
    const bool valid = u + v <= 1.0
        ? add(i, j, 1.0 - u - v) && add(i, j + 1, u) && add(i + 1, j, v)
        : add(i + 1, j + 1, u + v - 1.0) && add(i, j + 1, 1.0 - v) && add(i + 1, j, 1.0 - u);
    return valid ? std::optional<double>(height) : std::nullopt;
}

void View3DTerrain::slotAccepted()
{
    QStringList list = dialog->selectedFiles();
    if (!list.isEmpty() && QFileInfo(list[0]).isReadable()) {
        emit localMapSelected();
        loadFile(list[0]);
    }
}
void View3DTerrain::loadFile(const QString &fileName)
{
    // пока идет предыдущая загрузка, запоминаем карту и загрузим ее следом
    if(threadParser->isRunning())
    {
        pendingFile = fileName;
        return;
    }

    if(QFileInfo(fileName).isReadable() == false)
    {
        qWarning("Can't open terrain file %s", qPrintable(fileName));
        return;
    }
    requested = true;
    // файл открывает и читает сам поток разбора
    threadParser->setParserFile(mapH,fileName);
    currentFile = fileName;
    emit status(tr("Чтение карты %1").arg(QFileInfo(currentFile).fileName()));

    loadCompleate=false;
    threadParser->start(QThread::IdlePriority);
}
void View3DTerrain::slotThreadFinished()
{
    // запоздавший сигнал предыдущей загрузки, когда уже идет следующая
    if(threadParser->isRunning())
        return;
    loadCompleate = (mapH->dataVectors.isEmpty() == false);
    version++;
    const QString name = QFileInfo(currentFile).fileName();
    emit status(loadCompleate ? tr("Карта высот загружена: %1").arg(name)
                              : tr("Не удалось прочитать карту высот: %1").arg(name));
    if(pendingFile.isEmpty() == false)
    {
        // сигнал finished приходит до полной остановки потока
        threadParser->wait();
        QString next = pendingFile;
        pendingFile.clear();
        loadFile(next);
    }
}

View3DTerrain::~View3DTerrain()
{
     delete dialog;
}
ThreadParser::ThreadParser()
{

}
void ThreadParser::setParserFile(TASCII_MAP *mapH_, const QString &fileName_)
{
   mapH=mapH_;
   fileName=fileName_;
}
void ThreadParser::run()
{
    mapH->data.clear();
    mapH->validElevation.clear();
    mapH->dataVectors.clear();
    mapH->normals.clear();
    mapH->xllcorner = mapH->yllcorner = mapH->cellsize = std::numeric_limits<double>::quiet_NaN();
    mapH->ncols = 0;
    mapH->nrows = 0;
    mapH->minHeight = 0.0;
    mapH->maxHeight = 0.0;
    mapH->texture = QImage();
    // снимок карты: файл с тем же именем и расширением .jpg или .png
    if(fileName.isEmpty() == false)
    {
        const QFileInfo fi(fileName);
        for(const char *ext : {".jpg", ".png"})
        {
            const QString img = fi.path() + "/" + fi.completeBaseName() + ext;
            if(QFileInfo::exists(img) && mapH->texture.load(img))
                break;
        }
    }

    QFile file(fileName);
    if(file.open(QIODevice::ReadOnly | QIODevice::Text) == false)
    {
        qWarning("Can't open terrain file %s", qPrintable(fileName));
        return;
    }
    QTextStream out(&file);
    QStringList list=(out.readAll()).split("\n",QString::SkipEmptyParts);
    file.close();
    // заголовок ESRI ASCII Grid: ncols, nrows, xllcorner, yllcorner, cellsize[, nodata_value]
    if(list.size() < 6)
    {
        qWarning("Terrain file: wrong header");
        return;
    }
    long   ncols = 0, nrows = 0;
    double nodata = -9999.0;
    int    firstDataLine = 0;
    for(int i = 0; i < list.size() && i < 7; i++)
    {
        QStringList tempList = list[i].split(" ",QString::SkipEmptyParts);
        if(tempList.size() != 2)
            break;
        QString key = tempList[0].toLower();
        bool isNumber = false;
        double value = tempList[1].toDouble(&isNumber);
        if(isNumber == false)
            break;
        if(key == "ncols")          ncols = long(value);
        else if(key == "nrows")     nrows = long(value);
        else if(key == "xllcorner" || key == "xllcenter") mapH->xllcorner = value;
        else if(key == "yllcorner" || key == "yllcenter") mapH->yllcorner = value;
        else if(key == "cellsize")  mapH->cellsize = value;
        else if(key == "nodata_value") nodata = value;
        else break;
        firstDataLine = i + 1;
    }
    if(ncols < 2 || nrows < 2 || !std::isfinite(mapH->xllcorner) || !std::isfinite(mapH->yllcorner) ||
       !std::isfinite(mapH->cellsize) || mapH->cellsize <= 0.0)
    {
        qWarning("Terrain file: wrong header");
        return;
    }

    for(long i=firstDataLine;i<list.size();i++)
    {
        QVector<double> vec;
        const QStringList values = list[i].split(" ", QString::SkipEmptyParts);
        QBitArray valid(values.size());
        for (int j = 0; j < values.size(); ++j) {
            bool number = false;
            const double height = values[j].toDouble(&number);
            const bool measured = number && std::isfinite(height) && height != nodata;
            valid.setBit(j, measured);
            vec.push_back(measured ? height : 0.0);
        }
        if (!vec.isEmpty()) {
            mapH->data.push_back(vec);
            mapH->validElevation.push_back(valid);
        }
    }
    // файл может быть короче, чем указано в заголовке
    if(mapH->data.size() < nrows)
        nrows = mapH->data.size();
    for(long i=0;i<nrows;i++)
    {
        if(mapH->data[i].size() < ncols)
            ncols = mapH->data[i].size();
    }
    if(ncols < 2 || nrows < 2)
        return;

    // перевод в декартовые координаты: касательная плоскость в центре карты,
    // x - на север, z - на восток (как у объектов сцены), 1 единица = 1 м
    const double R = 6371000.0;
    const double lat0 = mapH->yllcorner + (nrows - 1) * mapH->cellsize / 2.0;
    const double lon0 = mapH->xllcorner + (ncols - 1) * mapH->cellsize / 2.0;
    const double cosLat0 = cos(gradToRadian(lat0));
    mapH->minHeight = mapH->maxHeight = mapH->data[0][0];
    for(long i=0;i<nrows;i++)
    {
        QVector<QVector3D> vec;
        // строки файла идут с севера на юг
        const double lat = mapH->yllcorner + (nrows - 1 - i) * mapH->cellsize;
        const double x = gradToRadian(lat - lat0) * R;
        for(long j=0;j<ncols;j++)
        {
            const double lon = mapH->xllcorner + j * mapH->cellsize;
            const double z = gradToRadian(lon - lon0) * R * cosLat0;
            const double h = mapH->data[i][j];
            mapH->minHeight = qMin(mapH->minHeight, h);
            mapH->maxHeight = qMax(mapH->maxHeight, h);
            vec.push_back(QVector3D(x, h, z));
        }
        mapH->dataVectors.push_back(vec);
    }
    // нормали по центральным разностям
    for(long i=0;i<nrows;i++)
    {
        QVector<QVector3D> vec;
        for(long j=0;j<ncols;j++)
        {
            const QVector3D &n0 = mapH->dataVectors[qMax(i-1,0L)][j];
            const QVector3D &s0 = mapH->dataVectors[qMin(i+1,nrows-1)][j];
            const QVector3D &w0 = mapH->dataVectors[i][qMax(j-1,0L)];
            const QVector3D &e0 = mapH->dataVectors[i][qMin(j+1,ncols-1)];
            QVector3D north = n0 - s0;   // вдоль +x
            QVector3D east  = e0 - w0;   // вдоль +z
            QVector3D n = QVector3D::crossProduct(east, north).normalized();
            if(n.y() < 0.0f)
                n = -n;
            vec.push_back(n);
        }
        mapH->normals.push_back(vec);
    }
    mapH->ncols = ncols;
    mapH->nrows = nrows;
}
