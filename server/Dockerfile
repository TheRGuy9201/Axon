FROM node:20

WORKDIR /app

# Copy package files and install dependencies
COPY package*.json ./
RUN npm install --production

# Copy server code
COPY . .

# Create directory for SQLite database
RUN mkdir -p /data

# Cloud Run sets PORT automatically
ENV PORT=8080
ENV DB_PATH=/tmp/ota.db

EXPOSE 8080

CMD ["node", "index.js"]